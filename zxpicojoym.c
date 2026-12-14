/* ===========================================================================
 * ZX PicoJoy - ZX Spectrum joystick & keyboard interface for the Pico (RP2040)
 * ===========================================================================
 * Two PIO state machines watch the Spectrum bus. Each waits for its own port
 * read, shifts the relevant GPIOs into the ISR and lets a DMA channel fetch
 * the byte to drive back onto the data bus, so the Spectrum is served entirely
 * in hardware with no CPU intervention.
 *
 * The seven joystick inputs (up/down/left/right + 3 buttons) can each be
 * mapped to a Kempston function or to any of the 40 keyboard keys. The current
 * mapping is baked into two lookup tables that the DMA reads directly.
 *
 * A 128x32 SSD1306 OLED plus 5 buttons provide the on-device menu for setting
 * the mappings, storing 8 user configs and applying 5 presets.
 *
 * See CHANGELOG.md for the version history.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Tom Dalby. See LICENSE for details.
 * =========================================================================== */
//
// ---------------------------------------------------------------------------
// includes
// ---------------------------------------------------------------------------
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "pico/stdlib.h"
#include "pico/stdio.h"
//
#include "zxpicojoym.pio.h"
#include "zxpicojoym_k.pio.h"
//
#include "hardware/pio.h"
#include "hardware/dma.h"
#include "hardware/flash.h"
#include "hardware/i2c.h" // for OLED
#include "hardware/sync.h" // not required for single thread but putting if I get bluetooth working 
//
// time in us, 500000=0.5seconds
#define SET_SPLASH 2000000 // 2 seconds
#define KEY_REPEAT_LONG 500000 // 0.5seconds
#define KEY_REPEAT_SHORT 200000 // 0.2seconds
#define MENU_TIMEOUT 10000000 // 10 seconds
#define HOLD_WAIT 1000000 // 1 second
#define BOUNCE_WAIT 50000 // 0.05seconds
//
// ---------------------------------------------------------------------------
// GPIO Assignments
// ---------------------------------------------------------------------------
// 0 A8/D0
#define PIN_A8D0    0
// 1 A9/D1
// 2 A10/D2
// 3 A11/D3
// 4 A12/D4
// 5 A13/D5
// 6 A14/D6
// 7 A15/D7
//
// 8 RIGHT (ph) rldu123m 
#define MAP_MBUDLR  0b1001111100000000
#define MAP_MBLR    0b1001001100000000
//
#define PIN_RIGHT   8
#define MAP_RIGHT   0b0000000100000000
// 9 LEFT (ph)
#define PIN_LEFT    9
#define MAP_LEFT    0b0000001000000000
// 10 DOWN (ph)
#define PIN_DOWN    10
#define MAP_DOWN    0b0000010000000000
// 11 UP (ph)
#define PIN_UP      11
#define MAP_UP      0b0000100000000000
// 12 BUTTON 1 (ph) also ENTER in MENU
#define PIN_B1      12
#define MAP_B1      0b0001000000000000
// 13 BUTTON 2 (ph)
#define PIN_B2      13
#define MAP_B2      0b0010000000000000
// 13 BUTTON 3 (ph)
#define PIN_B3      14
#define MAP_B3      0b0100000000000000
// 15 MENU (ph)
#define PIN_MENU    15
#define MAP_MENU    0b1000000000000000
// 16 ADDON
#define PIN_ADDON   16
// 17 DATAON
#define PIN_DATAON  17
// 18 A5RD
#define PIN_A5RD    18
// 19 KEMP
#define PIN_KEMP    19
// 20 KEYRD
#define PIN_KEYRD   20
// 21 NC
// 22 NC
// 23 NC
// 24 NC
// 25 NC
// 26 SDA (OLED)
#define PIN_SDA     26
// 27 SCL (OLED)
#define PIN_SCL     27
// 28 NC
//
// ---------------------------------------------------------------------------
// I/O Chips
// ---------------------------------------------------------------------------
// BUFFER 1 (3V3) DATA(A-B) -> DATON(P) Switches ON(0)/OFF(1)
// D0A8(P)   -> D0(E)
// D1A9(P)   -> D1(E)
// D2A10(P)   -> D2(E)
// D3A11(P)   -> D3(E)
// D4D12(P)   -> D4(E)
// D5A13(P)   -> D5(E)
// D6A14(P)   -> D6(E)
// D7A15(P)   -> D7(E)
// DATAON OE
//
// BUFFER 2 (3V3) ADD(B-A) -> ALWAY ON
// D0A8(P)  <- A8(E)
// D1A9(P)  <- A9(E)
// D2A10(P) <- A10(E)
// D3A11(P) <- A11(E)
// D4A12(P) <- A12(E)
// D5A13(P) <- A13(E)
// D6A14(P) <- A14(E)
// D7A15(P) <- A15(E)
// ADDON OE
//
// LOGIC OR (3V3)
// IORQ(E)+RD(E)+A0(E)   -> KEYRD(P)
// A5(E)+IORQ(E)+RD(E)   -> A5RD(O)
// A6(E)+A7(E)+A5RD(O)   -> KEMP(P)
//
// ---------------------------------------------------------------------------
// kempMap - which bit to alter for each button press
// keyRow - which address bit is unset for each key press
// keyCol - which bit to alter for each key press
// ---------------------------------------------------------------------------
    const uint8_t kempMap[]= {  0b00001000, // up
                                0b00000100, // down
                                0b00000010, // left
                                0b00000001, // right
                                0b00010000, // fire 1
                                0b00100000, // fire 2
                                0b01000000, // fire 3
                                0b00000000 }; // not connected
    //
    const uint8_t keyRow[]= { 0b00001000,0b00001000,0b00001000,0b00001000,0b00001000, // 1,2,3,4,5
                              0b00010000,0b00010000,0b00010000,0b00010000,0b00010000, // 6,7,8,9,0
                              0b00000100,0b00000100,0b00000100,0b00000100,0b00000100, // Q,W,E,R,T
                              0b00100000,0b00100000,0b00100000,0b00100000,0b00100000, // Y,U,I,O,P 
                              0b00000010,0b00000010,0b00000010,0b00000010,0b00000010, // A,S,D,F,G
                              0b01000000,0b01000000,0b01000000,0b01000000,0b01000000, // H,J,K,L,ENTER
                              0b00000001,0b00000001,0b00000001,0b00000001,0b00000001, // SHIFT,Z,X,C,V
                              0b10000000,0b10000000,0b10000000,0b10000000,0b10000000, // B,N,M,SS,SPACE
                              0 }; // (40) no key 
    //  
    const uint8_t keyCol[]= {   0b10111110, // 1
                                0b10111101, // 2
                                0b10111011, // 3 
                                0b10110111, // 4
                                0b10101111, // 5
                                //
                                0b10101111, // 6
                                0b10110111, // 7
                                0b10111011, // 8
                                0b10111101, // 9
                                0b10111110, // 0
                                //
                                0b10111110, // Q
                                0b10111101, // W
                                0b10111011, // E
                                0b10110111, // R
                                0b10101111, // T
                                //
                                0b10101111, // Y
                                0b10110111, // U
                                0b10111011, // I
                                0b10111101, // O
                                0b10111110, // P
                                //
                                0b10111110, // A
                                0b10111101, // S
                                0b10111011, // D
                                0b10110111, // F
                                0b10101111, // G
                                //
                                0b10101111, // H
                                0b10110111, // J
                                0b10111011, // K
                                0b10111101, // L
                                0b10111110, // ENTER
                                //
                                0b10111110, // SHIFT
                                0b10111101, // Z
                                0b10111011, // X
                                0b10110111, // C
                                0b10101111, // V
                                //
                                0b10101111, // B
                                0b10110111, // N
                                0b10111011, // M
                                0b10111101, // SS
                                0b10111110, // SPACE
                                //
                                0b00000000 // (40) no key
                                };
//
// ---------------------------------------------------------------------------
// OLED structure
// ---------------------------------------------------------------------------
typedef struct {
    uint8_t w;      // width 128
    uint8_t h;      // height 64
    uint8_t p;      // pages 8
    uint8_t a;      // i2c address of display
    i2c_inst_t *i;  // i2c connection instance
    bool e;         // whether display uses external vcc
    uint8_t *c;	    // display buffer with command
    uint8_t *b;	    // display buffer 
    size_t s;		// total display buffer size
} oled_t;
#define MEMSIZE 1025 // 128*64=8192bits -> 1024bytes + 1 byte
#define MEMS_OLED 0 // start of main buffer used for OLED buffer
uint8_t mem_buffer[MEMSIZE];

// DMA lookup table sizes and the "no key mapped" marker used in keyUsed[]
#define KEY_TABLE_SIZE  32768  // one byte per address the keyboard PIO reads
#define KEY_SCAN_SIZE   32512  // skip the last 256 entries - see the key table loop in main()
#define KEMP_TABLE_SIZE    128 // one byte per combination of the 7 inputs
#define KEY_NONE           40  // marker: nothing mapped to this input

//
// ---------------------------------------------------------------------------
// OLED command constants
// ---------------------------------------------------------------------------
#define SET_CONTRAST        0x81
#define SET_ENTIRE_ON       0xA4
#define SET_NORM_INV        0xA6
#define SET_DISP            0xAE
#define SET_MEM_ADDR        0x20
#define SET_COL_ADDR        0x21
#define SET_PAGE_ADDR       0x22
#define SET_DISP_START_LINE 0x40
#define SET_SEG_REMAP       0xA0
#define SET_MUX_RATIO       0xA8
#define SET_COM_OUT_DIR     0xC0
#define SET_DISP_OFFSET     0xD3
#define SET_COM_PIN_CFG     0xDA
#define SET_DISP_CLK_DIV    0xD5
#define SET_PRECHARGE       0xD9
#define SET_VCOM_DESEL      0xDB
#define SET_CHARGE_PUMP     0x8D
//
// ---------------------------------------------------------------------------
// functions
// ---------------------------------------------------------------------------
void runOLEDcmd(oled_t *pOLED,uint8_t v);
void dtoBuffer(uint8_t *to,const uint8_t *from);
void showOLED(oled_t *pOLED,uint8_t col,uint8_t page,size_t size);
void oledInit(oled_t *pOLED,uint8_t w,uint8_t h,uint8_t a,i2c_inst_t *i,bool e);
void pltIcons(uint8_t row,uint8_t col,const uint8_t *icon,uint8_t *to,bool invert);
void pltAllIcons(uint8_t *to,uint8_t iconStart,uint8_t iconPos, uint8_t maxNum);
void pltIcon(const uint8_t *icon,uint8_t *to);
void pltIconRX(const uint8_t *icon,uint8_t *to,uint8_t row,uint8_t xpos);
uint8_t getKey(oled_t *pOLED, uint8_t *to);
uint8_t getConfig(oled_t *pOLED, uint8_t *to,uint8_t iconsOff,uint8_t iconPos);
uint8_t getPreset(oled_t *pOLED, uint8_t *to);
uint8_t selPreset(oled_t *pOLED, uint8_t *to);
void menu(oled_t *pOLED, uint8_t *to);
void writeConfig();
void clrFlash(oled_t *pOLED, uint8_t *to);
void resetAll();
void doubleChr(uint8_t *buff,uint8_t chr,uint8_t col,uint8_t row,bool invert);
void printMsg(uint8_t *buff,uint8_t *msg,uint8_t row,uint8_t col,bool invert,bool dW);
//
// ---------------------------------------------------------------------------
// menu layout & navigation
// ---------------------------------------------------------------------------
#include "scr_img.h"
const uint8_t *scrimg[] = { scr0, // 0 (splash screen)
                            scr1, // 1 (joystick)
                            scr11, // 2 (config)
                            scr12, // 3 (re-define)
                            scr120,scr121,scr122,scr123,scr124,scr125,scr126, // 4,5,6,7,8,9,10 (button select)
                            scr13,scr14,scr15,scr16,scr17, // 11,12,13,14,15 (presets)
                            scr4, // 16 (info screen)
                            scr0a,scr0b // 17,18 (erase flash)
                             };       
#define maxScr 18       
#define presetScr 11                          
// ---------------------------------------------------------------------------
// action on enter press
// ---------------------------------------------------------------------------
// =0 do nothing
// <128 move to screen x
// =128 key selector
// =129 config selector
// =130 activate/de-activate
// =131-135 preset (kempston,sinclair1,sinclair2,cursor,keyboard)
const uint8_t scrEnter[] = {  0, // (0) scr0
                              2, // (1) scr1
                              129, // (2) scr11
                              4, // (3) scr12
                              128,128,128,128,128,128,128, // (4) scr120,scr121,scr122,scr123,scr124,scr125,scr126
                              131,132,133,134,135, // (11) scr13,scr14,scr15,scr16,scr17
                              255, // (16) scr4
                              0,0 // (17) scr0a,scr0b
                            };
// ---------------------------------------------------------------------------
// which screens to add icons to
// ---------------------------------------------------------------------------
#define add_csa 2 // config selected
#define add_atu 4
#define add_atd add_atu+1 
#define add_atl add_atd+1
#define add_atr add_atl+1
#define add_at1 add_atr+1
#define add_at2 add_at1+1
#define add_at3 add_at2+1 
#define add_cfg 16 // info
// ---------------------------------------------------------------------------
// next, previous what screen to move to (0 means can't move)
// ---------------------------------------------------------------------------
const uint8_t scrNext[] = { 0, // (0) scr0
                            0, // (1) scr1
                            3, // (2) scr11
                            0, // (3) scr12
                            5,6,7,8,9,10,0, // (4) scr120,scr121,scr122,scr123,scr124,scr125,scr126
                            12,13,14,15,0, // (11) scr13,scr14,scr15,scr16,scr17
                            1, // (16) scr4
                            0,0 // (17) scr0a,scr0b
                             };  
const uint8_t scrPrev[] = { 0, // (0) scr0
                            16, // (1) scr1
                            0, // (2) scr11
                            2, // (3) scr12
                            0,4,5,6,7,8,9, // (4) scr120,scr121,scr122,scr123,scr124,scr125,scr126
                            0,11,12,13,14, // (11) scr13,scr14,scr15,scr16,scr17
                            0, // (16) scr4
                            0,0 // (17) scr0a,scr0b                            
                             };    
// ---------------------------------------------------------------------------
// config layout 256bytes total, rotated 16x to help preserve flash, 4096byte sector used
// 0-2     | 3bytes  | ZX1 header
// 3-5     | 3bytes  | 24bit number to store number of flash erases (16,777,215)
// 6       | 1byte   | Which config slected 0-7
// 7-14    | 8bytes  | u,d,l,r,b1,b2,b3,spare (8bytes) working config
// 15-78   | 64bytes | u,d,l,r,b1,b2,b3,spare (8bytes) 8 configs (Atari)
// ---------------------------------------------------------------------------
// erase 4096byts but page is 256, code cycles through 16 pages before erase
// this helps preserve the flash as 16 cycles between each erase
// flash is good for 100k erases, assume you change config 32 times a day
// so 2 erase per day this would last 50k days or 136years!
// ---------------------------------------------------------------------------
const uint8_t config_d[]={'v','1','0', // (0) header
                          0,1, // (3) flash erase counter, starts at 1 to 65535, loops at 65535
                          0, // (5) config altered #, 1 altered, 0 not
                          0, // (6) which config 0-7 
                          16,15,13,14,17,7,7,7 // (7) working keymap (sinclair 1)
                         }; 
#define cfg_enum 3
#define cfg_alt cfg_enum+2
#define cfg_num cfg_alt+1 // config number 0-7
#define cfg_up cfg_num+1 // working config
#define cfg_ats cfg_up+8 // saved configs (also end of default config)
#define cfg_max 8 // max number of saved configs
#define cfg_presets 5 // max number of preset configs
uint8_t config_a[FLASH_PAGE_SIZE];
volatile uint8_t wPage;
// ---------------------------------------------------------------------------
// flash config allocated 256bytes
// if not present use default and create, otherwise read in
// ---------------------------------------------------------------------------
#define FLASH_TARGET_OFFSET (PICO_FLASH_SIZE_BYTES-FLASH_SECTOR_SIZE) // put config at the end of flash memory
const uint8_t *flash_target_contents = (const uint8_t *) (XIP_BASE + FLASH_TARGET_OFFSET);
// ---------------------------------------------------------------------------
// default keys and mappings
// 8 buttons in total
// ---------------------------------------------------------------------------
volatile uint8_t keySel[8]; 
const uint8_t keyPreset[40] = {  0, 1, 2, 3, 4, 5, 6, 7, // ku  kd  kl  kr  k1  k2 k3 nc
                                16,15,13,14,17,7,7,7, // '9' '8' '6' '7' '0' nc nc nc 
                                11,10, 8, 9,12,7,7,7, // '4' '3' '1' '2' '5' nc nc nc
                                14,13,12,15,17,7,7,7, // '7' '6' '5' '8' '0' nc nc nc
                                18,28,26,27,45,7,7,7, // 'Q' 'A' 'O' 'P' 'M' nc nc nc
                              }; 
const uint8_t *presetName[] = {"Kempston","Sinclair 1","Sinclair 2","Protek/Cursor","Keyboard"};
// ---------------------------------------------------------------------------
// key icons
//   0-ku  1-kd  2-kl  3-kr
//   4-k1  5-k2  6-k3  7-nc
//   8-1   9-2  10-3  11-4
//  12-5  13-6  14-7  15-8  
//  16-9  17-0  18-q  19-w
//  20-e  21-r  22-t  23-y
//  24-u  25-i  26-o  27-p
//  28-a  29-s  30-d  31-f
//  32-g  33-h  34-j  35-k
//  36-l  37-en 38-cs 39-z
//  40-x  41-c  42-v  43-b
//  44-n  45-m  46-ss 47-sp
// ---------------------------------------------------------------------------
#include "icons.h"
const uint8_t *icons[]={ scr110i00, scr110i01, scr110i02, scr110i03, scr110i04, scr110i05, // (0)
                         scr110i06, scr110i07, scr110i08, scr110i09, scr110i10, scr110i11, // (6)
                         scr110i00a, scr110i01a, scr110i02a, scr110i03a, scr110i04a, scr110i05a, // (12)
                         scr110i06a, scr110i07a, // (18)
                         scr110i08a,scr110i10a,scr110i11a, // (20)
                         
                         //key icons (23)
                         scr12i00, scr12i01, scr12i02, scr12i03, scr12i04, scr12i05, // (23)
                         scr12i06, scr12i07, scr12i08, scr12i09, scr12i10, scr12i11, // (29)
                         scr12i12, scr12i13, scr12i14, scr12i15, scr12i16, scr12i17, // (35)
                         scr12i18, scr12i19, scr12i20, scr12i21, scr12i22, scr12i23, // (41)
                         scr12i24, scr12i25, scr12i26, scr12i27, scr12i28, scr12i29, // (47)
                         scr12i30, scr12i31, scr12i32, scr12i33, scr12i34, scr12i35, // (53)
                         scr12i36, scr12i37, scr12i38, scr12i39, scr12i40, scr12i41, // (59)
                         scr12i42, scr12i43, scr12i44, scr12i45, scr12i46, scr12i47 // (65)
                        };
#define icon_alt 12
#define icon_preset 11 // preset icon
#define icon_alts 20
#define icon_key 23 // key icon start
#define icon_keyend 71
#include "zxfont_r.h" // sinclair font rotated for OLED
// ---------------------------------------------------------------------------
// main program - hardware bring-up, then the serve-menu-serve loop.
//
// Three phases:
//
//   1. Configure the address/data GPIOs, the control lines (ADDON/DATAON/KEYRD/
//      KEMP/A5RD held high so the interface stays off), and the joystick/menu
//      inputs with pull-ups. Then set up both PIO machines and their DMA chains,
//      initialise the OLED, and show the splash screen.
//
//   2. Config load. If MENU is held through the splash, erase flash to defaults.
//      Otherwise scan for the header, find the newest page, and copy it into
//      config_a. Falls back to clrFlash() if the sector is blank or corrupt.
//
//   3. Main loop. Rebuild the two DMA lookup tables from keySel[], hand the
//      control lines back to the PIO, blank the display, then idle until MENU is
//      pressed. On MENU the interface is held off (control pins driven high) so
//      the Spectrum never sees a half-built table, the menu runs, and the loop
//      starts again. The Spectrum is served entirely by PIO and DMA - nothing here
//      is on the critical path.
//
// On PICO boot all GPIO pins are set to input, 4ma drive strength, pull down and
// schmitt trigger enabled. On Spectrum boot M1 (read instruction) goes low after
// ~100ms so the interface needs to be stable before that happens.
// ---------------------------------------------------------------------------
int main(void) {
    // ---------------------------------------------------------------------------
    // initialise address/data GPIOs
    // ---------------------------------------------------------------------------
    gpio_init(PIN_A8D0); // data0
    gpio_set_dir(PIN_A8D0,GPIO_OUT); // set to out
    gpio_init(PIN_A8D0+1); // data1        
    gpio_set_dir(PIN_A8D0+1,GPIO_OUT); // set to out
    gpio_init(PIN_A8D0+2); // data2        
    gpio_set_dir(PIN_A8D0+2,GPIO_OUT); // set to out
    gpio_init(PIN_A8D0+3); // data3        
    gpio_set_dir(PIN_A8D0+3,GPIO_OUT); // set to out
    gpio_init(PIN_A8D0+4); // data4        
    gpio_set_dir(PIN_A8D0+4,GPIO_OUT); // set to out
    gpio_init(PIN_A8D0+5); // data5        
    gpio_set_dir(PIN_A8D0+5,GPIO_OUT); // set to out
    gpio_init(PIN_A8D0+6); // data6        
    gpio_set_dir(PIN_A8D0+6,GPIO_OUT); // set to out
    gpio_init(PIN_A8D0+7); // data7        
    gpio_set_dir(PIN_A8D0+7,GPIO_OUT); // set to out
    //
    // ---------------------------------------------------------------------------------------
    // initialise control GPIOs
    // ---------------------------------------------------------------------------------------
    gpio_init(PIN_ADDON); // address on(0)/off(1)
    gpio_set_dir(PIN_ADDON,GPIO_OUT); // set to out
    gpio_put(PIN_ADDON,1); // off till needed    
    gpio_init(PIN_DATAON); // data on(0)/off(1)
    gpio_set_dir(PIN_DATAON,GPIO_OUT); //  set to out
    gpio_put(PIN_DATAON,1); // off till needed
    gpio_init(PIN_KEYRD); // keyread
    gpio_set_dir(PIN_KEYRD,GPIO_OUT); //  set to out
    gpio_put(PIN_KEYRD,1); // off till needed
    // --------------------------------------------------------------------------------------- 
    // Keyboard is output when A0 low (+ IORQ + RD low) and A8-A15 match 
    //   0xfe  SHIFT, Z, X, C, V            0xef  0, 9, 8, 7, 6
    //   0xfd  A, S, D, F, G                0xdf  P, O, I, U, Y
    //   0xfb  Q, W, E, R, T                0xbf  ENTER, L, K, J, H
    //   0xf7  1, 2, 3, 4, 5                0x7f  SPACE, SYM SHFT, M, N, B
    // only monitoring A0 mirrors the ZX Spectrum ULA which only decodes A0 ignoring A1-A7
    // ---------------------------------------------------------------------------------------         
    gpio_init(PIN_KEMP); // kempston
    gpio_set_dir(PIN_KEMP,GPIO_OUT); //  set to out or off
    gpio_put(PIN_KEMP,1); // off till needed
    // --------------------------------------------------------------------------------------- 
    // Kempston joystick reads port 0x1F 
    // 0x001F 0b0000000000011111 A5,A6,A7 low (+ IORQ + RD low)
    // interface only monitors A5,A6 & A7 rather than the whole 16bit address
    // this mirrors original interface which was probably done for cost reasons
    // because it ignores lines A0–A4 (which are all 1 for port 31) and higher address 
    // lines A8–A15, the interface actually responds to multiple port addresses 
    // where A5, A6, and A7 are zero (such as $FF1F or other mirrored ports)
    // Checking three address lines (A5, A6, A7) was simple and distinct enough from 
    // standard ZX Spectrum ULA I/O usage (such as keyboard reading or printer ports) 
    // to prevent accidental triggering during normal program execution
    // --------------------------------------------------------------------------------------- 
    gpio_init(PIN_A5RD); // A5 (mouse) 
    gpio_set_dir(PIN_A5RD,GPIO_OUT); //  set to out
    gpio_put(PIN_A5RD,1); // off till needed    
    // ---------------------------------------------------------------------------------------    
    // kempston mouse reads 3 ports
    // 0xFBDF (x-axis)  0b1111101111011111 A5,A10 low
    // 0xFFDF (y-axis)  0b1111111111011111 A5 low
    // 0xFADF (buttons) 0b1111101011011111 A5,A8,A10 low
    // A5+IORQ+RD is mapped to GPIO 18
    // A8 is mapped to GPIO 0
    // A10 is mapped to GPIO 2
    // could work...
    // classic interfaces only monitored A5, A8, A9 & A10 (+ IORQ + RD)
    // like many classic Spectrum peripherals, they did not fully decode all 16 bits of the 
    // address bus (A0–A15), which means the ports can "mirror" across other address 
    // combinations where those specific lines match 
    // ---------------------------------------------------------------------------------------
    //
    // ---------------------------------------------------------------------------------------
    // for debugging
    // stdio_init_all();
    // while(!stdio_usb_connected());    
    // ---------------------------------------------------------------------------------------
    //
    // ---------------------------------------------------------------------------------------
    // initialise button GPIOs & pull-ups, all are pull up so active when connected to ground. 
    // this is the same as a hardware joystick
    // ---------------------------------------------------------------------------------------
    gpio_init(PIN_LEFT); 
    gpio_set_dir(PIN_LEFT,false); // input   
    gpio_pull_up(PIN_LEFT); // pull high so pressing goes low   
    gpio_init(PIN_RIGHT); 
    gpio_set_dir(PIN_RIGHT,false); // input        
    gpio_pull_up(PIN_RIGHT); 
    gpio_init(PIN_UP); 
    gpio_set_dir(PIN_UP,false); // input  
    gpio_pull_up(PIN_UP);
    gpio_init(PIN_DOWN); 
    gpio_set_dir(PIN_DOWN,false); // input  
    gpio_pull_up(PIN_DOWN);
    gpio_init(PIN_B1); 
    gpio_set_dir(PIN_B1,false); // input  
    gpio_pull_up(PIN_B1);
    gpio_init(PIN_B2); 
    gpio_set_dir(PIN_B2,false); // input       
    gpio_pull_up(PIN_B2); 
    gpio_init(PIN_B3); 
    gpio_set_dir(PIN_B3,false); // input       
    gpio_pull_up(PIN_B3); 
    gpio_init(PIN_MENU); 
    gpio_set_dir(PIN_MENU,false); // input    
    gpio_pull_up(PIN_MENU); 

    // DMA lookup tables, rebuilt by buildLookups() and read straight by the DMA.
    //
    // The PIO machines shift a pattern of GPIOs into the ISR and the address DMA
    // channel writes that pattern into the read-address register of the data
    // channel. The tables are therefore indexed directly by the GPIO pattern
    //
    // Both tables must stay naturally aligned so the DMA can address them
    // absolutely (see main()).
    volatile uint8_t keyOut[KEY_TABLE_SIZE] __attribute__((aligned (KEY_TABLE_SIZE)));
    volatile uint8_t kempOut[KEMP_TABLE_SIZE] __attribute__((aligned (KEMP_TABLE_SIZE)));    
    //
    // ---------------------------------------------------------------------------------------
    // Set-up PIO  (4 state machines (SM) per PIO, 2 PIOs in total)
    // 1 PIO used & 2 SMs
    // ---------------------------------------------------------------------------------------
    // PIO 0
    // initialise pins
    // ---------------------------------------------------------------------------------------
    PIO pio=pio0; // use pio 0
    // ---------------------------------------------------------------------------------------
    // initialise output GPIOs for use with PIO
    // ---------------------------------------------------------------------------------------    
    pio_gpio_init(pio,PIN_ADDON); // required when driving output
    pio_gpio_init(pio,PIN_DATAON); // required when driving output
    for(uint i=PIN_A8D0;i<PIN_A8D0+8;i++) pio_gpio_init(pio,i); // initialise all 8 output data pins
    // ---------------------------------------------------------------------------------------
    // keyboard (PIO 0, SM 1)
    // ---------------------------------------------------------------------------------------
    uint joy_data_sm=pio_claim_unused_sm(pio,true); // grab an free state machine from PIO 0
    uint joy_data_offset=pio_add_program(pio,&zxpicojoym_program); // get instruction memory offset for the loaded program
    pio_sm_config joy_data_config=zxpicojoym_program_get_default_config(joy_data_offset); // get the default state machine config    
    sm_config_set_in_pins(&joy_data_config,PIN_A8D0);
    sm_config_set_in_shift(&joy_data_config,false,true,15); // shift left input pins into ISR, autopush
    // set-up OUT data pins
    sm_config_set_out_pins(&joy_data_config,PIN_A8D0,8); // set OUT pin base & number (bits)
    sm_config_set_out_shift(&joy_data_config,true,false,8); // right shift 8 bits of OSR to pins (D0-D7) with autopull off
    pio_sm_set_consecutive_pindirs(pio,joy_data_sm,PIN_A8D0,8,true); // set all output pins to output
    // set-up SIDE SET pins
    sm_config_set_sideset_pins(&joy_data_config,PIN_ADDON);      
    pio_sm_set_consecutive_pindirs(pio,joy_data_sm,PIN_ADDON,2,true);   
    // initialise state machine but do not start yet
    pio_sm_init(pio,joy_data_sm,joy_data_offset,&joy_data_config); // reset state machine and configure it
    // 
    // ---------------------------------------------------------------------------------------
    // 2 DMAs for keyboard
    // 1 reads mem address from PIO GPIO pins -> 1 writes data from that address to PIO
    // ---------------------------------------------------------------------------------------
    int addr_chan=dma_claim_unused_channel(true);
    int data_chan=dma_claim_unused_channel(true);
    // DMA move the requested memory data to PIO for output *DATA*
    dma_channel_config data_dma=dma_channel_get_default_config(data_chan); // default configuration structure
    channel_config_set_high_priority(&data_dma,true); // all high priority channels are considered first
    // channel_config_set_dreq - Select a transfer request signal in a channel configuration object
    // pio_get_dreq - Return the DREQ to use for pacing transfers to/from a particular state machine FIFO
    channel_config_set_dreq(&data_dma,pio_get_dreq(pio,joy_data_sm,true)); // transfer data to PIO SM
    channel_config_set_transfer_data_size(&data_dma,DMA_SIZE_8); // transfer 8bits at a time    
    // channel_config_set_chain_to - Set DMA channel chain_to channel in a channel configuration object
    channel_config_set_chain_to(&data_dma,addr_chan); // trigger addr_chan when complete
    // Configure all DMA parameters
    dma_channel_configure(data_chan,                    // dma channel
                            &data_dma,                  // pointer to DMA config structure
                            &pio->txf[joy_data_sm],     // write to -> PIO FIFO
                            keyOut,                    // read from keyOut array (absolute memory address)
                            1,                          // 1 transfer
                            false);                     // do not start transfer, triggered by addr_dma
    // DMA move address from PIO into the data DMA config *ADDRESS*
    dma_channel_config addr_dma=dma_channel_get_default_config(addr_chan); // default configuration structure
    channel_config_set_high_priority(&addr_dma,true); // all high priority channels are considered first
    channel_config_set_dreq(&addr_dma,pio_get_dreq(pio,joy_data_sm,false)); // receive data from PIO
    channel_config_set_read_increment(&addr_dma,false); // read from same address
    channel_config_set_chain_to(&addr_dma,data_chan); // trigger data channel when complete
    dma_channel_configure(addr_chan,                                    // dma channel
                            &addr_dma,                                  // pointer to DMA config structure
                            &dma_channel_hw_addr(data_chan)->read_addr, // write to -> Data DMA read address
                            &pio->rxf[joy_data_sm],                     // read from <- PIO FIFO
                            1,                                          // 1 transfer
                            true);                                      // start transfer immediately
    //
    pio_sm_put(pio,joy_data_sm,((dma_channel_hw_addr(data_chan)->read_addr)>>15)); // put start memory address into PIO when added to the 15 gpios it gives the correct memory location
    // ---------------------------------------------------------------------------------------
    // kempston (PIO 0, SM 2)       
    // ---------------------------------------------------------------------------------------
    uint joy_k_data_sm=pio_claim_unused_sm(pio,true); // grab an free state machine from PIO 1
    uint joy_k_data_offset=pio_add_program(pio,&zxpicojoym_k_program); // get instruction memory offset for the loaded program
    pio_sm_config joy_k_data_config=zxpicojoym_k_program_get_default_config(joy_k_data_offset); // get the default state machine config    
    sm_config_set_in_pins(&joy_k_data_config,PIN_RIGHT);
    sm_config_set_in_shift(&joy_k_data_config,false,true,7); // shift left input pins into ISR, autopush
    // set-up OUT data pins
    sm_config_set_out_pins(&joy_k_data_config,PIN_A8D0,8); // set OUT pin base & number (bits)
    sm_config_set_out_shift(&joy_k_data_config,true,false,8); // right shift 8 bits of OSR to pins (D0-D7) with autopull off
    pio_sm_set_consecutive_pindirs(pio,joy_k_data_sm,PIN_A8D0,8,true); // set all output pins to output
    // set-up SIDE SET pins    
    sm_config_set_sideset_pins(&joy_k_data_config,PIN_ADDON);      
    pio_sm_set_consecutive_pindirs(pio,joy_k_data_sm,PIN_ADDON,2,true);
    // initialise state machine but do not start yet
    pio_sm_init(pio,joy_k_data_sm,joy_k_data_offset,&joy_k_data_config); // reset state machine and configure it
    // 
    // ---------------------------------------------------------------------------------------
    // 2 DMAs for kempston
    // 1 reads mem address from PIO GPIO pins -> 1 writes data from that address to PIO
    // ---------------------------------------------------------------------------------------
    int k_addr_chan=dma_claim_unused_channel(true);
    int k_data_chan=dma_claim_unused_channel(true);
    // DMA move the requested memory data to PIO for output *DATA*
    dma_channel_config k_data_dma=dma_channel_get_default_config(k_data_chan); // default configuration structure
    channel_config_set_high_priority(&k_data_dma,true); // all high priority channels are considered first
    // channel_config_set_dreq - Select a transfer request signal in a channel configuration object
    // pio_get_dreq - Return the DREQ to use for pacing transfers to/from a particular state machine FIFO
    channel_config_set_dreq(&k_data_dma,pio_get_dreq(pio,joy_k_data_sm,true)); // transfer data to PIO SM
    channel_config_set_transfer_data_size(&k_data_dma,DMA_SIZE_8); // transfer 8bits at a time    
    // channel_config_set_chain_to - Set DMA channel chain_to channel in a channel configuration object
    channel_config_set_chain_to(&k_data_dma,k_addr_chan); // trigger addr_chan when complete
    // Configure all DMA parameters
    dma_channel_configure(k_data_chan,                    // dma channel
                            &k_data_dma,                  // pointer to DMA config structure
                            &pio->txf[joy_k_data_sm],     // write to -> PIO FIFO
                            kempOut,                    // read from kempOut array (absolute memory address)
                            1,                          // 1 transfer
                            false);                     // do not start transfer, triggered by k_addr_dma
    // DMA move address from PIO into the data DMA config *ADDRESS*
    dma_channel_config k_addr_dma=dma_channel_get_default_config(k_addr_chan); // default configuration structure
    channel_config_set_high_priority(&k_addr_dma,true); // all high priority channels are considered first
    channel_config_set_dreq(&k_addr_dma,pio_get_dreq(pio,joy_k_data_sm,false)); // receive data from PIO
    channel_config_set_read_increment(&k_addr_dma,false); // read from same address
    channel_config_set_chain_to(&k_addr_dma,k_data_chan); // trigger data channel when complete
    dma_channel_configure(k_addr_chan,                                    // dma channel
                            &k_addr_dma,                                  // pointer to DMA config structure
                            &dma_channel_hw_addr(k_data_chan)->read_addr, // write to -> Data DMA read address
                            &pio->rxf[joy_k_data_sm],                     // read from <- PIO FIFO
                            1,                                          // 1 transfer
                            true);                                      // start transfer immediately
    //
    pio_sm_put(pio,joy_k_data_sm,((dma_channel_hw_addr(k_data_chan)->read_addr)>>7)); // put start memory address into PIO so when added to the 7 gpios it gives the correct memory location
    // ---------------------------------------------------------------------------------------
    // enable PIO SMs
    // ---------------------------------------------------------------------------------------
    pio_sm_set_enabled(pio,joy_data_sm,true); // enable state machine
    pio_sm_set_enabled(pio,joy_k_data_sm,true); // enable state machine
    // ---------------------------------------------------------------------------------------
    // initialise OLED
    // ---------------------------------------------------------------------------------------
    i2c_init(i2c1,400000); // 400KHz on i2c1
    gpio_set_function(PIN_SDA, GPIO_FUNC_I2C); // sda i2c1
    gpio_set_function(PIN_SCL, GPIO_FUNC_I2C); // scl i2c1
    gpio_pull_up(PIN_SDA);
    gpio_pull_up(PIN_SCL);
    oled_t oledDisp;
    oledInit(&oledDisp,128,64,0x3C,i2c1,false);
    // ---------------------------------------------------------------------------------------
    // decompress splashscreen & show for SET_SPLASH usecs
    // ---------------------------------------------------------------------------------------
    dtoBuffer(oledDisp.b,scrimg[0]);  
    showOLED(&oledDisp,0,0,0);      
    // ---------------------------------------------------------------------------------------
    // check for menu button press to see if flash erase is requested
    // ---------------------------------------------------------------------------------------    
    uint64_t lastPing=time_us_64();
    do {
        tight_loop_contents(); 
    } while(!gpio_get(PIN_MENU)&&((time_us_64()-lastPing)<SET_SPLASH)); // if menu held then wait
    if(!gpio_get(PIN_MENU)) { // if menu button still held down after SET_SPLASH then reset flash
        clrFlash(&oledDisp,oledDisp.b);
    } 
    else { // else just keep waiting till time runs out
        do {
            tight_loop_contents(); 
        } while((time_us_64()-lastPing)<SET_SPLASH);
    }
    // --------------------------------------------------------------------------------------- 
    // check flash & set-up keys etc...
    // ---------------------------------------------------------------------------------------    
    uint8_t crc=0;
    wPage=0;
    for(uint i=0;i<cfg_enum;i++) if(config_d[i]!=flash_target_contents[i]) crc++; // check 1st page for header
    // if header doesn't match copy default config into flash
    if(crc) {  
        clrFlash(&oledDisp,oledDisp.b);
    } else { // if config is already in flash copy into working config
        do { // find last page
            crc=0;
            wPage++;
            for(uint i=0;i<cfg_enum;i++) if(config_d[i]!=flash_target_contents[i+(wPage*FLASH_PAGE_SIZE)]) crc++; // check 1st page
        } while(wPage<15&&crc==0);
        if(crc>0) wPage--;
        // copy in the correct page to config
        for(uint i=0;i<FLASH_PAGE_SIZE;i++) config_a[i]=flash_target_contents[i+(wPage*FLASH_PAGE_SIZE)];          
    }
    resetAll(); // reset all keys etc... using flash config
    // ---------------------------------------------------------------------------------------
    // main loop     
    // ---------------------------------------------------------------------------------------
    while(true) { 
        // ---------------------------------------------------------------------------------------
        // build lookup tables, do this each loop as menu may change keys
        //
        // keyboard: IN 0xfe Reads keys (bit 0 to bit 4 inclusive)
        // monitor A0 to determine if 0xfe accessed
        //   0xfefe  SHIFT, Z, X, C, V            0xeffe  0, 9, 8, 7, 6
        //   0xfdfe  A, S, D, F, G                0xdffe  P, O, I, U, Y
        //   0xfbfe  Q, W, E, R, T                0xbffe  ENTER, L, K, J, H
        //   0xf7fe  1, 2, 3, 4, 5                0x7ffe  SPACE, SYM SHFT, M, N, B
        // A8-A15 set to:
        //   254 (11111110) - SHIFT, Z, X, C, V
        //   253 (11111101) - A, S, D, F, G
        //   251 (11111011) - Q, W, E, R, T
        //   247 (11110111) - 1, 2, 3, 4, 5
        //   239 (11101111) - 0, 9, 8, 7, 6
        //   223 (11011111) - P, O, I, U, Y
        //   191 (10111111) - ENTER, L, K, J, H
        //   127 (01111111) - SPACE, SYM SHFT, M, N, B        
        // ---------------------------------------------------------------------------------------
        // check each key if kempston or keyboard
        // adjust kempMask & lookup table to match the exact set-up
        // kempMask 0b01111111 b3 b2 b1 u d l r
        // ---------------------------------------------------------------------------------------        
        // key icons
        //   0-ku  1-kd  2-kl  3-kr
        //   4-k1  5-k2  6-k3  7-nc
        //   8-1   9-2  10-3  11-4
        //  12-5  13-6  14-7  15-8  
        //  16-9  17-0  18-q  19-w
        //  20-e  21-r  22-t  23-y
        //  24-u  25-i  26-o  27-p
        //  28-a  29-s  30-d  31-f
        //  32-g  33-h  34-j  35-k
        //  36-l  37-en 38-cs 39-z
        //  40-x  41-c  42-v  43-b
        //  44-n  45-m  46-ss 47-sp    
        // ---------------------------------------------------------------------------------------
        // keySel = udlr123x -> keys
        // ---------------------------------------------------------------------------------------
        // ---------------------------------------------------------------------------------------
        // build the lookup tables from the current mapping (the menu may have
        // changed it, so they are rebuilt on every pass of the main loop)
        //
        // keySel order : 0=up 1=down 2=left 3=right 4=b1 5=b2 6=b3
        //   a value of 0-6 selects a Kempston function, 7 is "not connected"
        //   and 8 or more selects a key (value - 8 indexes keyRow/keyCol)
        // table order  : 0=right 1=left 2=down 3=up 4=b1 5=b2 6=b3
        //   this matches the order of the bits the PIO shifts into the DMA address
        // ---------------------------------------------------------------------------------------
        uint8_t kempOn=0;
        uint8_t keyUsed[7]; // the key each input is mapped to, derived from keySel
        static const uint8_t selOrder[7]={3,2,1,0,4,5,6};
        static const uint8_t kempBit[7]={0b0000001,0b0000010,0b0000100,
                                         0b0001000,0b0010000,0b0100000,0b1000000};
        for(uint i=0;i<KEMP_TABLE_SIZE;i++) kempOut[i]=0x00; // reset kempOut
        for(uint n=0;n<7;n++) {
            uint8_t s=keySel[selOrder[n]];
            if(s<8) { // Kempston function or not connected
                keyUsed[n]=KEY_NONE;
                if(s<7) { // 7 = not connected so there is nothing to add
                    uint8_t data=kempMap[s];
                    kempOn++;
                    // a 0 bit in the index means the input is pressed (pulled up)
                    for(uint i=0;i<KEMP_TABLE_SIZE;i++) if(!(i&kempBit[n])) kempOut[i]|=data;
                }
            } else {
                keyUsed[n]=s-8; // mapped to a keyboard key
            }
        }
        // ---------------------------------------------------------------------------------------
        // keyboard lookup table
        //
        // indexed by the 15 bits the PIO shifts into the DMA address:
        //   b0-b7 = A8-A15, b8-b14 = right..b3 (a 0 bit means the input is pressed)
        // the entry holds the column byte of the key so the PIO can output it
        // directly onto the data bus
        // ---------------------------------------------------------------------------------------
        // index = (keyRow column bits) + (input bits << 8), so the PIO's
        // shifted-in pattern is the address the DMA reads from
        uint8_t keyOn=0;
        static const uint16_t keyBit[7]={0b000000100000000,0b000001000000000,
                                         0b000010000000000,0b000100000000000,
                                         0b001000000000000,0b010000000000000,
                                         0b100000000000000};
        for(uint i=0;i<KEY_TABLE_SIZE;i++) keyOut[i]=0x00; // reset keyOut
        for(uint n=0;n<7;n++) {
            if(keyUsed[n]>=KEY_NONE) continue; // nothing mapped to this input
            uint16_t mask=keyBit[n]|keyRow[keyUsed[n]];
            // KEY_SCAN_SIZE stops 256 short of the end of the table: every entry
            // in that range has all 7 inputs released, which can never satisfy a
            // mask (each one needs its own input bit to be 0) so they stay empty
            for(uint i=0;i<KEY_SCAN_SIZE;i++) if(!(i&mask)) {
                if(keyOut[i]) keyOut[i]&=keyCol[keyUsed[n]];
                else keyOut[i]=keyCol[keyUsed[n]];
            }
            keyOn++;
        }
        // ---------------------------------------------------------------------------------------
        // turn on GPIOs as required
        // ---------------------------------------------------------------------------------------   
        if(kempOn) {
            gpio_set_dir(PIN_KEMP,GPIO_IN); // switch kempston back to input
            gpio_set_dir(PIN_A5RD,GPIO_IN); // switch A5RD back to input     
        }
        if(keyOn) gpio_set_dir(PIN_KEYRD,GPIO_IN); // switch key read back to input
        // ---------------------------------------------------------------------------------------
        // set-up all done so blank screen to show ready
        // ---------------------------------------------------------------------------------------   
        memset(oledDisp.b,0x00,oledDisp.s); // clear screen buffer
        showOLED(&oledDisp,0,0,0);     
        runOLEDcmd(&oledDisp,SET_DISP|0x00); // off      
        // ---------------------------------------------------------------------------------------
        // everything is handled by DMA so this just loops till MENU pressed
        // ---------------------------------------------------------------------------------------
        do {
            tight_loop_contents();
        } while(gpio_get(PIN_MENU)==1); // stop on menu button
        // ---------------------------------------------------------------------------------------
        // switch off PIO by setting input PINs to ouput and setting high
        // ---------------------------------------------------------------------------------------
        gpio_set_dir(PIN_KEYRD,true); // switch key read to out
        gpio_put(PIN_KEYRD,1); // force off
        gpio_set_dir(PIN_KEMP,true); // switch kempston to out
        gpio_put(PIN_KEMP,1); // force off
        gpio_set_dir(PIN_A5RD,true); // switch A5RD to out
        gpio_put(PIN_A5RD,1); // force off **fixed v0.8**       
        // ---------------------------------------------------------------------------------------
        // launch menu
        // ---------------------------------------------------------------------------------------
        menu(&oledDisp,oledDisp.b);
    } // loop back to top
    return 0;
}
// ---------------------------------------------------------------------------
// clrFlash - wipe the stored configuration and restore factory defaults.
//
// Reached two ways: holding MENU for the duration of the splash screen at
// power-on, and automatically at boot when the flash header is missing or does
// not match config_d[] (a blank or corrupt sector).
//
//   1. Builds a fresh 256-byte page in config_a - default header, zeroed erase
//      counter, Sinclair 1 default mapping - and replicates that mapping into
//      all 8 saved slots so every slot starts usable.
//   2. Erases the whole 4 KiB sector and programs page 0. Interrupts are disabled
//      around both calls: the XIP window cannot be read while the flash is busy
//      and this code itself runs from flash.
//   3. Spins the two cog screens (scr0a/scr0b) as a progress indicator so the
//      user sees the erase rather than a blank panel.
//
// wPage returns to 0 because page 0 is the live page after the erase.
// input:
//   pOLED - OLED structure
//   to - OLED screen buffer
// ---------------------------------------------------------------------------
void clrFlash(oled_t *pOLED, uint8_t *to) {
    memset(config_a,0x00,FLASH_PAGE_SIZE); // clear whole config
    for(uint i=0;i<cfg_ats;i++) config_a[i]=config_d[i]; // copy in default
    for(uint j=0;j<8;j++) { // copy default key config into all the configs 8 in total
        for(uint i=0;i<8;i++) {
            config_a[cfg_ats+i+(j*8)]=config_d[cfg_up+i];
        }
    }
    wPage=0; // reset page counter
    uint32_t intrpts=save_and_disable_interrupts(); // disable interrupts to prevent issues
    flash_range_erase(FLASH_TARGET_OFFSET, FLASH_SECTOR_SIZE); // erase flash sector 
    flash_range_program(FLASH_TARGET_OFFSET,config_a,FLASH_PAGE_SIZE); // write page
    restore_interrupts(intrpts);
    for(uint i=0;i<10;i++) { // show rotating cog to show something happening
        dtoBuffer(to,scr0a);  
        showOLED(pOLED,0,0,0);             
        sleep_ms(100); 
        dtoBuffer(to,scr0b);        
        showOLED(pOLED,0,0,0);             
        sleep_ms(100); 
    }
}
// ---------------------------------------------------------------------------
// resetAll - commit the working config to the live mapping.
//
// config_a[cfg_up..cfg_up+7] holds the mapping in use; keySel[] is the copy the
// lookup-table builder reads. They are reconciled only here, so every path that
// changes the config calls resetAll() straight after mutating config_a and before
// writeConfig().
//
// Takes no arguments because both arrays are file scope. It is deliberately the
// single commit point, which is what keeps the altered flag and the saved config
// in step.
// ---------------------------------------------------------------------------
void resetAll() {
    // copy from working config to key select
    for(uint i=0;i<8;i++) keySel[i]=config_a[cfg_up+i];
}
// ---------------------------------------------------------------------------
// menu - the main menu loop: browse screens, edit mappings, manage configs.
//
// Entered when MENU is pressed. It owns a small screen stack: currentScr is the
// screen being shown, scrBack[] remembers up to 5 levels for BACK, and level
// tracks stack depth. The screen tables scrEnter/scrNext/scrPrev drive all
// navigation, so adding or moving a screen means editing those tables rather
// than this function.
//
// Startup: waits for MENU release, and if the button is still held after
// HOLD_WAIT it jumps straight to the preset menu and returns - that is the
// "hold MENU for presets" shortcut.
//
// Main loop, per iteration:
//   - Redraws the screen only when it changed (dtoBuffer + optional icon overlay
//     via the switch on the screen index, then showOLED).
//   - Samples buttons with key repeat: first press after KEY_REPEAT_LONG, then
//     repeating at KEY_REPEAT_SHORT while held.
//   - RIGHT/LEFT move to scrNext/scrPrev (0 = cannot move there).
//   - B1 (ENTER) dispatches on scrEnter[currentScr]:
//         0      nothing
//         <128   push a screen, recording the current one in scrBack[]
//         128    key selector -> stores the chosen key for that input
//         129    config sub-menu (select / save / save-as / reset / preset)
//         255    debug screen, shown while ENTER is held
//     Anything that changes the mapping sets config_a[cfg_alt] and calls
//     writeConfig() then resetAll().
//   - MENU goes back a level, or to the preset menu if held for HOLD_WAIT.
//
// Exits when the user backs out to screen 0, or after MENU_TIMEOUT of inactivity,
// then waits for all buttons to release so the return press is not re-read.
//
// input:
//   pOLED - OLED structure
//   to - OLED screen buffer
// ---------------------------------------------------------------------------
void menu(oled_t *pOLED, uint8_t *to) {
    uint8_t message[17]; // space for 16char message for OLED
    uint64_t menuTimeStart=time_us_64();
    uint8_t sel;
    // wait for button release
    do {
        tight_loop_contents();
    } while(!gpio_get(PIN_MENU)&&(time_us_64()-menuTimeStart)<HOLD_WAIT);
    runOLEDcmd(pOLED,SET_DISP|0x01); // turn OLED on
    // if menu buton still held down show preset menu
    if(!gpio_get(PIN_MENU)&&(time_us_64()-menuTimeStart)>=HOLD_WAIT) {
        sel=getPreset(pOLED,to);
        return;
    }
    // ---------------------------------------------------------------------------
    // rest of the menu
    // ---------------------------------------------------------------------------
    uint8_t currentScr=1;
    uint8_t prevScr=0;
    uint8_t scrBack[5];
    uint8_t level=0;
    for(uint i=0;i<5;i++) scrBack[i]=0; // allow up to 5 backs (5 levels down)
    uint32_t c=0,d=0xFFFFFFFF; // d preset so the first pass always samples fresh
    uint64_t keyRepeat=KEY_REPEAT_LONG;
    uint64_t lastPing;
    menuTimeStart=time_us_64(); // reset timer
    do {
        if((currentScr)!=prevScr) { // only update if screen changes
            dtoBuffer(to,scrimg[currentScr]); 
            // ---------------------------------------------------------------------------
            // check if need to add an icon to the screen     
            // ---------------------------------------------------------------------------
            switch(currentScr) {
                // config select
                case add_csa:
                    if(config_a[cfg_num]<cfg_max) {
                        if(config_a[cfg_alt]) pltIcon(icons[config_a[cfg_num]+icon_alt],to);
                        else pltIcon(icons[config_a[cfg_num]],to);
                    }
                    else {
                        if(config_a[cfg_alt]) pltIcon(icons[icon_alts+2],to);
                        else pltIcon(icons[icon_preset],to);
                    }
                break;
                // info screen
                case add_cfg:
                    // plot key icons
                    pltIconRX(icons[keySel[4]+icon_key],to,0,10); //b1                    
                    pltIconRX(icons[keySel[0]+icon_key],to,0,42); //up
                    pltIconRX(icons[keySel[5]+icon_key],to,0,74); //b2
                    //
                    pltIconRX(icons[keySel[2]+icon_key],to,1,10); //left
                    pltIconRX(scr4i,to,1,42); //middle
                    pltIconRX(icons[keySel[3]+icon_key],to,1,74); //right
                    //
                    pltIconRX(icons[keySel[6]+icon_key],to,2,10); //b3
                    pltIconRX(icons[keySel[1]+icon_key],to,2,42); //down                    
                break;
                // Keys
                // up
                case add_atu:
                    pltIcon(icons[keySel[0]+icon_key],to);
                break;
                // up
                case add_atd:
                    pltIcon(icons[keySel[1]+icon_key],to);
                break;   
                // left
                case add_atl:
                    pltIcon(icons[keySel[2]+icon_key],to);
                break;
                // right
                case add_atr:
                    pltIcon(icons[keySel[3]+icon_key],to);
                break;                    
                // b1
                case add_at1:
                    pltIcon(icons[keySel[4]+icon_key],to);
                break;            
                // b2
                case add_at2:
                    pltIcon(icons[keySel[5]+icon_key],to);
                break;      
                // b3
                case add_at3:
                    pltIcon(icons[keySel[6]+icon_key],to);
                break;                 
                                
                // do nothing
                default:
                break;
            }
            //
            showOLED(pOLED,0,0,0); // show screen 
            prevScr=currentScr; // update previous screen
        }
        // ---------------------------------------------------------------------------
        // check for button press
        // ---------------------------------------------------------------------------
        c=gpio_get_all()&MAP_MBLR;
        if(c==d) { // key repeat?
            lastPing=time_us_64();
            do {
                busy_wait_ms(100);                
                c=gpio_get_all()&MAP_MBLR;    
            } while(c==d&&((time_us_64()-lastPing)<keyRepeat));
            if(c==d) keyRepeat=KEY_REPEAT_SHORT;
            else {
                keyRepeat=KEY_REPEAT_LONG;
                d=c;
            }
        } 
        else {
            keyRepeat=KEY_REPEAT_LONG;
            d=c;
        }
        // key has been pressed if not same as mask
        if(c!=MAP_MBLR) {
            menuTimeStart=time_us_64(); // reset timer for menu timeout
            // right button
            if((c&MAP_RIGHT)==0) { // move to next screen if allowed
                if(scrNext[currentScr]>0) {
                    currentScr=scrNext[currentScr];
                } 
            }
            // left button
            else if((c&MAP_LEFT)==0) { // move to previous screen if allowed
                if(scrPrev[currentScr]>0) {
                    currentScr=scrPrev[currentScr];
                } 
            }
            // ---------------------------------------------------------------------------
            // enter pressed, multiple options based on screen
            // =0 do nothing
            // <128 move to screen x
            // =128 key selector
            // =129 config selector
            // =130 activate **not used here**
            // =131-134 preset (kempston,sinclair1,sinclair2,cursor) **not used here**
            // =255 debug screen
            // ---------------------------------------------------------------------------        
            else if((c&MAP_B1)==0) { 
                if(scrEnter[currentScr]>0) {
                    // do something other than move to another screen
                    if(scrEnter[currentScr]>=128) {
                        // go to key selector
                        if(scrEnter[currentScr]==128) { 
                            sel=getKey(pOLED,to);   
                            // anything but back button update
                            if(sel!=99) { 
                                config_a[currentScr-add_atu+cfg_up]=keySel[currentScr-add_atu]=sel;
                                config_a[cfg_alt]=1;
                                writeConfig(); // store new config #                                    
                                resetAll(); // load in new config                                  
                            }
                        }
                        // enter config sub-menu
                        else if(scrEnter[currentScr]==129) {
                            uint8_t iconPos=0;                            
                            do {
                                if(config_a[cfg_num]>=cfg_max) sel=getConfig(pOLED,to,2,iconPos); // block out save & delete
                                else sel=getConfig(pOLED,to,0,iconPos);
                                memset(to,0x00,pOLED->s); // clear screen buffer                          
                                if(sel!=99) {
                                    // select a config
                                    if(sel<8) {
                                        config_a[cfg_num]=sel;
                                        for(uint i=0;i<8;i++) config_a[cfg_up+i]=config_a[(sel*8)+cfg_ats+i];
                                        config_a[cfg_alt]=0;                                     
                                        writeConfig(); // store new config #                                    
                                        resetAll(); // load in new config   
                                        sprintf(message,"Config %d",config_a[cfg_num]+1);
                                        printMsg(to,message,0,0,false,true);
                                        sprintf(message,"Selected");
                                        printMsg(to,message,2,0,false,true);
                                        showOLED(pOLED,0,0,0);    
                                        busy_wait_ms(1000); // 1 second delay   
                                    }    
                                    // save a config
                                    else if(sel==8&&config_a[cfg_num]<cfg_max) { // 8=save
                                        memset(to,0x00,pOLED->s); // clear screen buffer   
                                        // copy the working mapping into the slot before storing it,
                                        // otherwise the slot keeps its old mapping in flash
                                        for(uint i=0;i<8;i++) config_a[(config_a[cfg_num]*8)+cfg_ats+i]=config_a[cfg_up+i];
                                        config_a[cfg_alt]=0;
                                        writeConfig();
                                        resetAll();
                                        sprintf(message,"Config %d",config_a[cfg_num]+1);
                                        printMsg(to,message,0,0,false,true);
                                        sprintf(message,"Saved");
                                        printMsg(to,message,2,0,false,true);
                                        showOLED(pOLED,0,0,0);    
                                        busy_wait_ms(1000); // 1 second delay                                        
                                    } 
                                    // copy a config
                                    else if(sel==9) { // save as
                                        memset(to,0x00,pOLED->s); // clear screen buffer
                                        dtoBuffer(to,scrimg[currentScr+1]); 
                                        sel=getConfig(pOLED,to,1,0);                                                            
                                        if(sel!=99) {
                                            memset(to,0x00,pOLED->s); // clear screen buffer                                          
                                            config_a[cfg_num]=sel;
                                            for(uint i=0;i<8;i++) {
                                                config_a[(sel*8)+cfg_ats+i]=config_a[cfg_up+i];
                                            }
                                            config_a[cfg_alt]=0;
                                            writeConfig();
                                            resetAll();
                                            sprintf(message,"Saved To");
                                            printMsg(to,message,0,0,false,true);                                        
                                            sprintf(message,"Config %d",sel+1);
                                            printMsg(to,message,2,0,false,true);
                                            sprintf(message,"-> Now Active");
                                            printMsg(to,message,4,0,false,true);                                        
                                            showOLED(pOLED,0,0,0);    
                                            busy_wait_ms(1000); // 1 second delay     
                                        }                                                                 
                                    } 
                                    // reset a config
                                    else if(sel==10&&config_a[cfg_num]<cfg_max) { // 10=reset config to default
                                        memset(to,0x00,pOLED->s); // clear screen buffer   
                                        for(uint i=0;i<8;i++) config_a[cfg_up+i]=config_a[(config_a[cfg_num]*8)+cfg_ats+i]=config_d[cfg_up+i];
                                        config_a[cfg_alt]=0;
                                        writeConfig();
                                        resetAll();
                                        sprintf(message,"Config %d",config_a[cfg_num]+1);
                                        printMsg(to,message,0,0,false,true);     
                                        sprintf(message,"Reset to Default");
                                        printMsg(to,message,2,0,false,true);  
                                        showOLED(pOLED,0,0,0);    
                                        busy_wait_ms(1000); // 1 second delay                                                                                                                      
                                    }
                                    // preset config
                                    else if(sel==11) {
                                        if(getPreset(pOLED,to)==99) {
                                            sel=128; // back button pressed in preset menu so just show config menu again
                                            iconPos=11;
                                        }
                                    }
                                }
                            } while(sel==128); // loop if from a preset back button
                        }  
                        else if(scrEnter[currentScr]==255) {
                            memset(to,0x00,pOLED->s); // clear screen buffer
                            if(config_a[cfg_num]<cfg_max) sprintf(message,"Config #%d",config_a[cfg_num]+1);
                            else if(config_a[cfg_num]-8<cfg_presets) sprintf(message,"%s",presetName[config_a[cfg_num]-8]);
                            else sprintf(message,"Config #%d",config_a[cfg_num]+1);
                            if(config_a[cfg_alt]) strcat(message,"(a)");
                            printMsg(to,message,0,0,false,true);  
                            sprintf(message,"Page #%d",wPage);
                            printMsg(to,message,2,0,false,true);
                            sprintf(message,"Erase #%d",config_a[cfg_enum]*256+config_a[cfg_enum+1]);
                            printMsg(to,message,4,0,false,true);
                            sprintf(message,"D:%02d:%02d:%02d:%02d",config_a[cfg_up],config_a[cfg_up+1],config_a[cfg_up+2],config_a[cfg_up+3]);
                            printMsg(to,message,6,0,false,false);                            
                            sprintf(message,"B:%02d:%02d:%02d:%02d",config_a[cfg_up+4],config_a[cfg_up+5],config_a[cfg_up+6],config_a[cfg_up+7]);                            
                            printMsg(to,message,7,0,false,false);                                                        
                            showOLED(pOLED,0,0,0);   
                            do {
                                tight_loop_contents();
                            } while(!gpio_get(PIN_B1)); // only show while enter pressed
                        }  
                        prevScr=0; // force screen re-draw
                    } 
                    // move to sub-level screen
                    else {
                        level++;
                        scrBack[level]=currentScr;
                        currentScr=scrEnter[currentScr]; 
                    }
                }
                menuTimeStart=time_us_64(); // reset timer
            }
            // menu is back button or hold to enter preset menu
            else if((c&MAP_MENU)==0) {
                // check for hold, if held down then goto to preset
                menuTimeStart=time_us_64(); // reset timer
                do {
                    tight_loop_contents();
                } while(!gpio_get(PIN_MENU)&&(time_us_64()-menuTimeStart)<HOLD_WAIT);
                if(!gpio_get(PIN_MENU)&&(time_us_64()-menuTimeStart)>=HOLD_WAIT) {
                    sel=getPreset(pOLED,to);
                    prevScr=99; // force screen re-draw  
                    menuTimeStart=time_us_64(); // reset timer after preset to stop auto return               
                } else if(level==0) currentScr=0;
                else currentScr=scrBack[level--];
            }
        }
        //
    } while(currentScr>0&&(time_us_64()-menuTimeStart)<MENU_TIMEOUT); // if=0 or no button pressed for 5seconds, then exit menu 
    do {
        busy_wait_us(BOUNCE_WAIT);
    } while((gpio_get_all()&MAP_MBUDLR)!=MAP_MBUDLR); // wait for keyup   
}
// ---------------------------------------------------------------------------
// writeConfig - persist config_a to flash, rotating pages to spread wear.
//
// The config sector is 4096 bytes = 16 pages of 256. Instead of erasing on every
// save, each save reprograms the next page and erases only when the counter wraps
// to page 0, multiplying the ~100k erase rating by 16.
//
// Flash programming can only clear bits, so re-writing a page that already holds
// data would corrupt it - hence the erase is tied to the wrap, not the save.
//
// The erase counter is 24-bit across config_a[cfg_enum] and config_a[cfg_enum+1],
// low byte rolling into high at 0. The boot routine scans forward for the last
// page whose header still matches, so this counter is what locates the newest
// page after a reset.
//
// Interrupts are off for the whole operation: the XIP window is unavailable while
// the flash is busy, and the page counter must not be observed mid-update.
// ---------------------------------------------------------------------------
void writeConfig() {
    uint32_t intrpts=save_and_disable_interrupts();    
    wPage++;
    if(wPage==16) wPage=0;    
    if(wPage==0) {
        flash_range_erase(FLASH_TARGET_OFFSET, FLASH_SECTOR_SIZE);
        config_a[cfg_enum+1]++;
        if(config_a[cfg_enum+1]==0) config_a[cfg_enum]++;
    }
    flash_range_program(FLASH_TARGET_OFFSET+(wPage*FLASH_PAGE_SIZE), config_a, FLASH_PAGE_SIZE);
    restore_interrupts(intrpts);    
}
// ---------------------------------------------------------------------------
// getKey - icon grid for choosing which key an input is mapped to.
//
// Draws a 3x4 window of the 48 key icons starting at iconStart, with the
// selected cell inverted. RIGHT/LEFT scroll the window by 4, UP/DOWN by one row,
// both wrapping at the ends; B1 confirms and MENU/back cancels. Returns the icon
// index (0-47) or 99.
//
// The returned index is a key position, not a stored value - the caller converts
// it into a config value (value + 8) when writing keySel[].
//
// Scrolling wraps rather than clamps: moving off either end jumps to the opposite
// end of the icon set, so all 48 keys stay reachable.
//
// Times out after MENU_TIMEOUT and returns 99, which the caller treats as "no
// change".
//
// input:
//   pOLED - OLED structure
//   to - OLED screen buffer
// return:
//   x - which icon/key selected (0-47)
//   99 - exit/back
// ---------------------------------------------------------------------------
uint8_t getKey(oled_t *pOLED, uint8_t *to) {
    uint32_t c=0,d=0xFFFFFFFF; // d preset so the first pass always samples fresh
    uint32_t keyRepeat=KEY_REPEAT_LONG;
    uint64_t lastPing;    
    uint8_t iconPos=0;
    uint8_t iconStart=icon_key;
    // always start at the top
    pltAllIcons(to,iconStart,iconPos,12); // show icon selector
    showOLED(pOLED,0,0,0);
    do {
        busy_wait_us(BOUNCE_WAIT);
    } while((gpio_get_all()&MAP_MBUDLR)!=MAP_MBUDLR); // wait for keyup
    //
    uint64_t menuTimeStart=time_us_64();
    do {
        c=gpio_get_all()&MAP_MBUDLR;
        if(c==d) { // key repeat?
            lastPing=time_us_64();
            do {
                busy_wait_ms(100);                
                c=gpio_get_all()&MAP_MBUDLR;    
            } while(c==d&&((time_us_64()-lastPing)<keyRepeat));
            if(c==d) keyRepeat=KEY_REPEAT_SHORT;
            else {
                keyRepeat=KEY_REPEAT_LONG;
                d=c;
            }
        } 
        else {
            keyRepeat=KEY_REPEAT_LONG;
            d=c;
        }
        if((c&MAP_RIGHT)==0) { // next icon inc. wrap
            iconPos++;
            if(iconStart<(icon_keyend-12)) {
                if(iconPos==12) {
                    iconPos-=4;
                    iconStart+=4;
                }
            } else if(iconPos==12) {
                iconPos=0;
                iconStart=icon_key;
            }         
        }
        else if((c&MAP_LEFT)==0) { // previous icon inc. wrap
            if(iconPos==0&&iconStart==icon_key) {
                iconPos=11;
                iconStart=(icon_keyend-12);
            } else if(iconPos==0) {
                iconPos+=3;
                iconStart-=4;
            } else {
                iconPos--;
            }   
        }
        else if((c&MAP_UP)==0) { // up 1 icon row inc. wrap
            if(iconPos>3) {
                iconPos-=4;
            } else if(iconStart>(3+icon_key)) {
                iconStart-=4;
            } else {
                iconStart=(icon_keyend-12);
                iconPos+=8;
            }
        }
        else if((c&MAP_DOWN)==0) { // down 1 icon row inc. wrap
            if(iconPos<8) {
                iconPos+=4;
            } else if(iconStart<(icon_keyend-12)) {
                iconStart+=4;
            } else {
                iconStart=icon_key;
                iconPos-=8;
            }
        }
        else if((c&MAP_B1)==0) { // enter pressed return which icon (key) selected
            while((gpio_get_all()&MAP_MBUDLR)!=MAP_MBUDLR) {
                tight_loop_contents();
            }            
            return iconPos+iconStart-icon_key;            
        }
        else if((c&MAP_MENU)==0) { // back pressed
            while((gpio_get_all()&MAP_MBUDLR)!=MAP_MBUDLR) {
                tight_loop_contents();
            }            
            return 99;
        }        
        if(c!=MAP_MBUDLR) { // if something pressed update screen
            pltAllIcons(to,iconStart,iconPos,12);
            showOLED(pOLED,0,0,0); 
            menuTimeStart=time_us_64(); // reset timer
        }
    } while((time_us_64()-menuTimeStart)<MENU_TIMEOUT);
    return 99;
}
// ---------------------------------------------------------------------------
// getPreset - apply a chosen preset and confirm it on screen.
//
// Thin wrapper over selPreset(): the picker returns an index into keyPreset[],
// and this function copies those 8 mapping values into the working config, marks
// the config as a preset (config_a[cfg_num] = cfg_max + sel, which is what hides
// the save/delete icons), persists it and reloads the live mapping.
//
// The preset is applied immediately and written to flash - it is not staged - so
// a preset takes effect even if the user never copies it into a numbered config.
// To make a preset permanent in a slot, use the config menu's save-as.
//
// Shows a three-line confirmation and holds it for 1 second. Returns the preset
// index, or 99 if the picker was backed out of or timed out.
//
// input:
//   pOLED - OLED structure
//   to - OLED screen buffer
// returns sel from selPreset
// ---------------------------------------------------------------------------
uint8_t getPreset(oled_t *pOLED, uint8_t *to) {
    uint8_t sel;
    uint8_t message[17]; // space for 16char message for OLED
    sel=selPreset(pOLED,to);
    if(sel!=99) {
        memset(to,0x00,pOLED->s); // clear screen buffer  
        for(uint i=0;i<8;i++) config_a[cfg_up+i]=keyPreset[i+(sel*8)];
        config_a[cfg_alt]=0;
        config_a[cfg_num]=cfg_max+sel; // config number is now preset not an actual config
        writeConfig();                 
        resetAll(); // load in new config                           
        sprintf(message,"%s",presetName[sel]);
        printMsg(to,message,0,0,false,true);
        sprintf(message,"Preset");
        printMsg(to,message,2,0,false,true);
        sprintf(message,"Selected");
        printMsg(to,message,4,0,false,true);                            
        showOLED(pOLED,0,0,0);    
        busy_wait_ms(1000); // 1 second delay  
    }
    return(sel);   
}
// ---------------------------------------------------------------------------
// selPreset - the preset picker (Kempston, Sinclair 1, Sinclair 2,
//             Protek/Cursor, Keyboard).
//
// Walks the preset screens using the same scrNext/scrPrev/scrEnter tables as the
// main menu, so navigation stays consistent. B1 confirms and returns
// scrEnter[currentScr] - 131 minus 131, i.e. 0-4, the index into keyPreset[] and
// presetName[]; MENU or timeout returns 99.
//
// Does not apply anything itself - getPreset() does that - which is why it is safe
// to call from both the hold-MENU shortcut and the config sub-menu.
//
// input:
//   pOLED - OLED structure
//   to - OLED screen buffer
// return:
//   x - which preset selected (0-4)
//   99 - exit/back
// ---------------------------------------------------------------------------
uint8_t selPreset(oled_t *pOLED, uint8_t *to) {
    dtoBuffer(to,scrimg[presetScr]); 
    showOLED(pOLED,0,0,0); // show screen 
    do {
        busy_wait_us(BOUNCE_WAIT);
    } while((gpio_get_all()&MAP_MBUDLR)!=MAP_MBUDLR); // wait for keyup
    uint8_t currentScr=presetScr;
    uint8_t prevScr=presetScr;
    uint64_t keyRepeat=KEY_REPEAT_LONG;
    uint32_t c=0,d=0xFFFFFFFF; // d preset so the first pass always samples fresh
    uint64_t menuTimeStart=time_us_64();
    uint64_t lastPing;
    do {
        if(currentScr!=prevScr) { // only update if screen changes
            dtoBuffer(to,scrimg[currentScr]); 
            showOLED(pOLED,0,0,0); // show screen 
            prevScr=currentScr; // update previous screen
        }
        // ---------------------------------------------------------------------------
        // check for button press
        // ---------------------------------------------------------------------------
        c=gpio_get_all()&MAP_MBLR;
        if(c==d) { // key repeat?
            lastPing=time_us_64();
            do {
                busy_wait_ms(100);                
                c=gpio_get_all()&MAP_MBLR;    
            } while(c==d&&((time_us_64()-lastPing)<keyRepeat));
            if(c==d) keyRepeat=KEY_REPEAT_SHORT;
            else {
                keyRepeat=KEY_REPEAT_LONG;
                d=c;
            }
        } 
        else {
            keyRepeat=KEY_REPEAT_LONG;
            d=c;
        }
        // key has been pressed if not same as mask
        if(c!=MAP_MBLR) {
            menuTimeStart=time_us_64(); // reset timer for menu timeout
            // right button
            if((c&MAP_RIGHT)==0) { // move to next screen if allowed
                if(scrNext[currentScr]>0) {
                    currentScr=scrNext[currentScr];
                } 
            }
            // left button
            else if((c&MAP_LEFT)==0) { // move to previous screen if allowed
                if(scrPrev[currentScr]>0) {
                    currentScr=scrPrev[currentScr];
                } 
            }     
            //enter
            else if((c&MAP_B1)==0) { 
                return(scrEnter[currentScr]-131);   
            }   
            // menu is back button
            else if((c&MAP_MENU)==0) {
                do {
                    busy_wait_us(BOUNCE_WAIT);
                } while((gpio_get_all()&MAP_MBUDLR)!=MAP_MBUDLR); // wait for keyup              
                return(99);
            }                     
        }
    } while((time_us_64()-menuTimeStart)<MENU_TIMEOUT);
    return(99); // timeout so return
}
// ---------------------------------------------------------------------------
// pltAllIcons - draw a 3-row x 4-column grid of icons (up to 12).
//
// The window starts at icon iconStart and cell iconPos is drawn inverted to show
// the current selection. maxNum limits how many cells are drawn, used by the
// config menu where fewer slots exist - it also stops early rather than
// overwriting with blanks.
//
// Thin wrapper: each cell is delegated to pltIcons().
//
// input:
//   to - OLED screen buffer
//   iconStart - index of the first icon in the window
//   iconPos - which cell (0-11) is inverted as selected
//   maxNum - how many cells to draw
// ---------------------------------------------------------------------------
void pltAllIcons(uint8_t *to,uint8_t iconStart,uint8_t iconPos, uint8_t maxNum) {
    uint8_t row; // 0-2
    uint8_t col; // 0-3
    for(row=0;row<3;row++)
        for(col=0;col<4;col++) {
            if(((row*4)+col)==maxNum) break;
            if(((row*4)+col)==iconPos) pltIcons(row,col,icons[(row*4)+col+iconStart],to,true);
            else pltIcons(row,col,icons[(row*4)+col+iconStart],to,false);
        }
}
// ---------------------------------------------------------------------------
// pltIcon - plot one icon centred near the bottom of the screen, used to preview
//           the mapping for a single input.
//
// A 32x24 icon is 96 bytes, three byte-planes of 32. The offsets (640/768/896 + 48)
// place it in the lower-centre of the 128x64 frame buffer; the icon data is
// already rotated for the panel, so no shifting is needed here.
//
// input:
//   icon - compressed icon data
//   to - OLED screen buffer
// ---------------------------------------------------------------------------    
void pltIcon(const uint8_t *icon,uint8_t *to) {
    uint8_t buffer[96]; //32x3 (3*8=24bits)
    dtoBuffer(buffer,icon);
    for(uint i=0;i<32;i++) {
            to[i+640+48]=buffer[i];
            to[i+768+48]=buffer[i+32];
            to[i+896+48]=buffer[i+64];
    }
}
// ---------------------------------------------------------------------------
// pltIconRX - plot one icon at a chosen row and column, with bit shifting so it
//             can straddle byte boundaries.
//
// Same icon as pltIcon(), but placed anywhere on the screen rather than fixed to
// the centre. Because an icon is 24 pixels tall and the frame buffer is arranged
// in 8-pixel pages, a non-aligned row means each icon byte has to be split across
// two buffer bytes - hence the shifts and the OR-with-screen in the row==1 and
// else branches.
//
// Used by the info screen (the directional pad layout) and by the config menu to
// overwrite individual grid cells.
//
// input:
//   icon - compressed icon data
//   to - OLED screen buffer
//   row - which of the 3 icon rows (0-2)
//   xpos - horizontal pixel position
// ---------------------------------------------------------------------------
void pltIconRX(const uint8_t *icon,uint8_t *to,uint8_t row,uint8_t xpos) {
    uint8_t buffer[96]; //32x3 (3*8=24bits)
    dtoBuffer(buffer,icon);

    if(row==0) {
        for(uint i=0;i<32;i++) {
            to[i+xpos]=buffer[i];
            to[i+128+xpos]=buffer[i+32];
            to[i+256+xpos]=buffer[i+64]&0b00111111;
        }
    }
    else if(row==1) {
        for(uint i=0;i<32;i++) {
            to[i+256+xpos]|=buffer[i]<<5; // 3 pixel rows OR with screen
            to[i+384+xpos]=buffer[i]>>3|buffer[i+32]<<5; // 8 pixel rows, 5 from 1 & 3 from 2
            to[i+512+xpos]=buffer[i+32]>>3|buffer[i+64]<<5; // 8 pixel rows, 5 from 2 & 3 from 3
            to[i+640+xpos]=(buffer[i+64]>>3)&0b00000111|to[i+640+xpos]&0b11111000; // 5 from 3 OR with screen
        }
    }
    else {
        for(uint i=0;i<32;i++) {
            to[i+640+xpos]=buffer[i]<<2|to[i+640+xpos]&0b00000111; // 2bytes from top
            to[i+768+xpos]=buffer[i]>>6|buffer[i+32]<<2; // bottom 6bytes
            to[i+896+xpos]=buffer[i+32]>>6|buffer[i+64]<<2;
        }
    }
}
// ---------------------------------------------------------------------------
// pltIcons - decompress one icon into a specific cell of the 3x4 grid.
//
// Backs pltAllIcons(). The icon is 32x24 and the grid cell is 32 wide, so columns
// line up exactly (offset col*32), but rows do not: the three icon rows fall at
// different page boundaries, which is why the pixel packing differs per row and
// why row 0 masks off the top 2 bits of its third byte.
//
// invert XORs a mask over the icon interior to draw the selected cell in reverse.
// The mask is per-row and deliberately excludes the border pixels so neighbouring
// icons are not disturbed.
//
// input:
//   row - which grid row (0-2)
//   col - which grid column (0-3)
//   icon - compressed icon data
//   to - OLED screen buffer
//   invert - draw inverted (selected)
// ---------------------------------------------------------------------------
void pltIcons(uint8_t row,uint8_t col,const uint8_t *icon,uint8_t *to,bool invert) {
    uint8_t buffer[96];
    dtoBuffer(buffer,icon);
    //
    // ---------------------------------------------------------------------------
    // need to plot the icon differently dependent on the row as not exact fit
    // ---------------------------------------------------------------------------    
    if(row==0) {
        for(uint i=0;i<32;i++) {
            to[i+(col*32)]=buffer[i];
            to[i+128+(col*32)]=buffer[i+32];
            to[i+256+(col*32)]=buffer[i+64]&0b00111111;
        }
        if(invert) { // show inverted icon, mask bits
            for(uint j=2;j<30;j++) {
                to[j+(col*32)]^=0b11111100;
                to[j+128+(col*32)]^=0b11111111;
                to[j+256+(col*32)]^=0b00001111;
            }
        }
    }
    else if(row==1) {
        for(uint i=0;i<32;i++) {
            to[i+256+(col*32)]|=buffer[i]<<5; // 3 pixel rows OR with screen
            to[i+384+(col*32)]=buffer[i]>>3|buffer[i+32]<<5; // 8 pixel rows, 5 from 1 & 3 from 2
            to[i+512+(col*32)]=buffer[i+32]>>3|buffer[i+64]<<5; // 8 pixel rows, 5 from 2 & 3 from 3
            to[i+640+(col*32)]=(buffer[i+64]>>3)&0b00000111; // 5 from 3 OR with screen
        }
        if(invert) {
            for(uint j=2;j<30;j++) {
                to[j+256+(col*32)]^=0b10000000;
                to[j+384+(col*32)]^=0b11111111;
                to[j+512+(col*32)]^=0b11111111;
                to[j+640+(col*32)]^=0b00000001;        
            }
        }        
    }
    else {
        for(uint i=0;i<32;i++) {
            to[i+640+(col*32)]|=buffer[i]<<2; // 2bytes from top
            to[i+768+(col*32)]=buffer[i]>>6|buffer[i+32]<<2; // bottom 6bytes
            to[i+896+(col*32)]=buffer[i+32]>>6|buffer[i+64]<<2;
        }
        if(invert) {
            for(uint j=2;j<30;j++) {
                to[j+640+(col*32)]^=0b11110000;
                to[j+768+(col*32)]^=0b11111111;
                to[j+896+(col*32)]^=0b00111111;
            }
        }
    }
}
// ---------------------------------------------------------------------------
// getConfig - icon grid for choosing a config slot.
//
// Shows either the 8 numbered slots or, depending on iconsOff, a restricted view:
//   0 - full grid of 12 (8 slots + save/save-as/reset/preset actions)
//   1 - "Save To #?" - slots only, for save-as
//   2 - slots plus two replacement icons, used when a preset is active so the
//        save and delete actions are hidden (a preset cannot be saved directly,
//        only copied into a numbered slot via save-as)
//
// RIGHT/LEFT step through the visible cells, skipping the gaps left by
// iconsOff==2 so the hidden slots are not selectable. B1 returns the cell index
// (0-11), MENU or timeout returns 99.
//
// The caller interprets the returned index: 0-7 select a slot, 8 saves, 9 saves-as,
// 10 resets to default, 11 opens the preset menu.
//
// input:
//   pOLED - OLED structure
//   to - OLED screen buffer
//   iconsOff - 0 full grid, 1 slots only, 2 slots with save/delete replaced
//   iconPos - initially selected cell
// return:
//   x - which icon selected (0-11)
//   99 - exit/back
// ---------------------------------------------------------------------------
uint8_t getConfig(oled_t *pOLED, uint8_t *to,uint8_t iconsOff,uint8_t iconPos) {
    uint32_t c=0,d=0xFFFFFFFF; // d preset so the first pass always samples fresh
    uint32_t keyRepeat=KEY_REPEAT_LONG;
    uint64_t lastPing;    
    uint64_t menuTimeStart=time_us_64();  
    uint8_t message[17];
    uint8_t iconEnd;
    //
    memset(to,0x00,pOLED->s); // clear screen buffer        
    if(iconsOff==1) {
        sprintf(message,"Save To #?");
        printMsg(to,message,6,0,false,true);
        iconEnd=8;
    }
    else {
        iconEnd=12;
    }
    pltAllIcons(to,0,iconPos,iconEnd); // show icon selector    
    //replace save and delete if required
    if(iconsOff==2) {
        pltIconRX(icons[icon_alts],to,2,0);
        pltIconRX(icons[icon_alts+1],to,2,64);
    }
    showOLED(pOLED,0,0,0);
    do {
        busy_wait_us(BOUNCE_WAIT);
    } while((gpio_get_all()&MAP_MBUDLR)!=MAP_MBUDLR); // wait for keyup
    do {
        c=gpio_get_all()&MAP_MBUDLR;
        if(c==d) { // key repeat?
            lastPing=time_us_64();
            do {
                busy_wait_ms(100);                
                c=gpio_get_all()&MAP_MBUDLR;    
            } while(c==d&&((time_us_64()-lastPing)<keyRepeat));
            if(c==d) keyRepeat=KEY_REPEAT_SHORT;
            else {
                keyRepeat=KEY_REPEAT_LONG;
                d=c;
            }
        } 
        else {
            keyRepeat=KEY_REPEAT_LONG;
            d=c;
        }
        if((c&MAP_RIGHT)==0) { // next icon inc. wrap
            iconPos++;
            if(iconsOff==2) {
                if(iconPos==8) iconPos++;
                if(iconPos==10) iconPos++;
            }
            if(iconPos==iconEnd) iconPos=0;
        }                
        else if((c&MAP_LEFT)==0) { // previous icon inc. wrap
            if(iconPos==0) iconPos=iconEnd;
            iconPos--;
            if(iconsOff==2) {
                if(iconPos==8) iconPos--;
                if(iconPos==10) iconPos--;
            }            
        }
        else if((c&MAP_B1)==0) { // enter pressed return which icon selected
            while((gpio_get_all()&MAP_MBUDLR)!=MAP_MBUDLR) {
                tight_loop_contents();
            }            
            return iconPos;
        }
        else if((c&MAP_MENU)==0) { // back pressed
            while((gpio_get_all()&MAP_MBUDLR)!=MAP_MBUDLR) {
                tight_loop_contents();
            }            
            return 99;
        }        
        if(c!=MAP_MBUDLR) { // if something pressed update screen
            pltAllIcons(to,0,iconPos,iconEnd);
            if(iconsOff==2) {
                pltIconRX(icons[icon_alts],to,2,0);
                pltIconRX(icons[icon_alts+1],to,2,64);
            }          
            showOLED(pOLED,0,0,0); 
            menuTimeStart=time_us_64(); // reset timer
        }   
    } while((time_us_64()-menuTimeStart)<MENU_TIMEOUT);
    return 99;        
}
// ---------------------------------------------------------------------------
// oledInit - initialise the SSD1306 panel and fill in the oled_t structure.
//
// Issues the standard SSD1306 start-up command sequence: memory addressing mode,
// display start line, segment remap, multiplex ratio, COM scan direction, display
// offset, COM pin configuration, clock divide, pre-charge, VCOM level, contrast,
// then display on. Two settings depend on the external-power flag e - the
// pre-charge and charge-pump values differ for an externally powered panel.
//
// The structure is where the driver keeps its geometry: w and h in pixels, p = h/8
// pages, and s = p*w as the frame buffer size. It points c at mem_buffer[MEMS_OLED]
// and reserves the first byte as the data/control command byte, so b is the pixel
// area itself.
//
// The buffer layout is Co=0, D/C#=1 followed by 1024 pixel bytes: one byte is 8
// vertical pixels, 128 bytes per page, 8 pages for a 64-pixel height.
//
// *based on Python version https://github.com/makerportal/rpi-pico-ssd1306
// input:
//   pOLED - pointer to the OLED structure
//   w - screen width (128)
//   h - screen height (64)
//   a - screen address
//   i - i2c instance
//   e - external power true/false (false)
// *based on Python version https://github.com/makerportal/rpi-pico-ssd1306
// ---------------------------------------------------------------------------
void oledInit(oled_t *pOLED,uint8_t w,uint8_t h,uint8_t a,i2c_inst_t *i,bool e) {
    //
    // ---------------------------------------------------------------------------
    // copy inputs to the structure
    // ---------------------------------------------------------------------------
    pOLED->w=w;
    pOLED->h=h;
    pOLED->p=h/8;
    pOLED->a=a;
    pOLED->i=i;
    pOLED->e=e;
    pOLED->s=(pOLED->p)*(pOLED->w); // buffer size p*w (1024bytes)
    pOLED->c=&mem_buffer[MEMS_OLED];
    memset(pOLED->c,0x00,pOLED->s+1);
    pOLED->b=pOLED->c;
    *pOLED->b++=0x40; // Co=0, D/C#=1
    runOLEDcmd(pOLED,SET_DISP|0x00); // turn display off 
    runOLEDcmd(pOLED,SET_MEM_ADDR); // address setting
    runOLEDcmd(pOLED,0x00); // horizontal
    runOLEDcmd(pOLED,SET_DISP_START_LINE|0x00); // resolution and layout
    runOLEDcmd(pOLED,SET_SEG_REMAP|0x01); // column addr 127 mapped to SEG0
    runOLEDcmd(pOLED,SET_MUX_RATIO);
    runOLEDcmd(pOLED,h-1);
    runOLEDcmd(pOLED,SET_COM_OUT_DIR|0x08); // scan from COM[N] to COM0
    runOLEDcmd(pOLED,SET_DISP_OFFSET);
    runOLEDcmd(pOLED,0x00);
    runOLEDcmd(pOLED,SET_COM_PIN_CFG);
    runOLEDcmd(pOLED,w>2*h?0x02:0x12);
    runOLEDcmd(pOLED,SET_DISP_CLK_DIV); // timing and driving scheme
    runOLEDcmd(pOLED,0x80);
    runOLEDcmd(pOLED,SET_PRECHARGE);
    runOLEDcmd(pOLED,pOLED->e?0x22:0xF1);
    runOLEDcmd(pOLED,SET_VCOM_DESEL);
    runOLEDcmd(pOLED,0x30); // 0.83*Vcc
    runOLEDcmd(pOLED,SET_CONTRAST); // display
    runOLEDcmd(pOLED,0x7F); // half
    runOLEDcmd(pOLED,SET_ENTIRE_ON); // output follows RAM contents
    runOLEDcmd(pOLED,SET_NORM_INV); // not inverted
    runOLEDcmd(pOLED,SET_CHARGE_PUMP); // charge pump
    runOLEDcmd(pOLED,pOLED->e?0x10:0x14);
    runOLEDcmd(pOLED,SET_DISP|0x01); // turn display on
    showOLED(pOLED,0,0,0); // clear screen
}
// ---------------------------------------------------------------------------
// showOLED - set the display window and transfer the frame buffer over I2C.
//
// Sets the column and page address window, then writes the buffer in one blocking
// I2C transfer. s==0 means the whole buffer (pOLED->s + 1, including the leading
// command byte), so showOLED(&disp,0,0,0) is the normal full refresh.
//
// Cost: roughly 4ms per page, ~26ms for the full frame at 400kHz. Since every menu
// redraw sends all 8 pages, this dominates menu latency - sending only the changed
// pages would be the obvious optimisation.
//
// input:
//   pOLED - pointer to the OLED structure
//   c - column offset (0-127)
//   p - page offset (0-7)
//   s - bytes to send (0 = whole buffer)
// ---------------------------------------------------------------------------
void showOLED(oled_t *pOLED,uint8_t c,uint8_t p,size_t s) {
    if(s==0) s=pOLED->s+1;
    runOLEDcmd(pOLED,SET_COL_ADDR);
    runOLEDcmd(pOLED,c);
    runOLEDcmd(pOLED,pOLED->w-1-c);
    runOLEDcmd(pOLED,SET_PAGE_ADDR);
    runOLEDcmd(pOLED,p);
    runOLEDcmd(pOLED,pOLED->p-1-p);
    i2c_write_blocking(pOLED->i,pOLED->a,pOLED->c,s,false);
}
// ---------------------------------------------------------------------------
// runOLEDcmd - send one command byte to the panel.
//
// Prefixes the byte with 0x80 (Co=1, D/C#=0) so the SSD1306 reads it as a command
// rather than display data. Every call is its own I2C transfer, which is why the
// start-up sequence in oledInit is a series of these.
//
// Based on the Python version.
//
// input:
//   pOLED - pointer to OLED structure
//   v - the command
// ---------------------------------------------------------------------------
void runOLEDcmd(oled_t *pOLED,uint8_t v) {
    uint8_t s[2]={0x80,v}; // Co=1, D/C#=0
    i2c_write_blocking(pOLED->i,pOLED->a,s,2,false);
}
// ---------------------------------------------------------------------------
// dtoBuffer - inflate an LZ-compressed screen or icon into a buffer.
//
// Token format, decoded in a single pass:
//   128        end marker
//   0-127      literal run: copy the next c+1 bytes straight through
//   129-255    back-reference: copy (c-126) bytes from (o+1) bytes back, where o
//              is the following offset byte
//
// The 256-byte backwards window and greedy parser make compression weak but the
// decoder trivially cheap - a few cycles per byte with no tables or stack, which
// matters because screens are inflated on every menu redraw.
//
// Screens compress to a few hundred bytes each, so the whole set fits comfortably
// in flash and is decompressed into the frame buffer on demand.
//
// Note the caller must size the destination correctly: screens are 1024 bytes,
// icons 96.
//
// input:
//   to - destination buffer
//   from - compressed data
// ---------------------------------------------------------------------------
void dtoBuffer(uint8_t *to,const uint8_t *from) { 
    uint i=0,j=0,k;
    uint8_t c,o;
    do {
        c=from[j++];
        if(c==128) return;
        else if(c<128) {
            for(k=0;k<c+1;k++) to[i++]=from[j++];
        }
        else {
            o=from[j++]; // offset
            for(k=0;k<(c-126);k++) {
                to[i]=to[i-(o+1)];
                i++;
            }
        }
    } while(true);
}
// ===========================================================================
// singleChr - draw one character at single height into the frame buffer.
//
// The font is stored rotated 90 degrees (zxfont_r), so each character is 8 column
// bytes and drawing a glyph means transposing: for each of the 8 font bytes, the
// 8 bits are gathered into one buffer byte that becomes a vertical run of pixels.
// That bit-gathering loop is the transpose.
//
// Position is computed as (row * 128) + (col * 8): 128 bytes per page, 8 bytes per
// character cell, giving a 16x8 grid of single-height characters.
//
// invert XORs the gathered byte with 0xffff before storing, so it inverts the
// glyph and its background.
//
// input:
//   buff - buffer to plot char into
//   chr - character (font index = chr - 32)
//   col - which column (0-15)
//   row - which row (0-7 pages)
//   invert - true to invert char
// ===========================================================================
void singleChr(uint8_t *buff,uint8_t chr,uint8_t col,uint8_t row,bool invert) {
    uint16_t conv,fontAdder;
    uint16_t pos=(row*128)+(col*8);
    uint i,j;
    fontAdder=(chr-32)*8;
    for(j=0;j<8;j++) {
        // create a single byte
        for(i=0,conv=0;i<8;i++) conv|=(zxfont_r[fontAdder+j]&(1<<i));
        if(invert) conv^=0xffff;
        buff[j+pos]=(uint8_t)conv; // row one
    }
}
// ===========================================================================
// doubleChr - draw one character at double height into the frame buffer.
//
// Same transpose as singleChr(), but each gathered 16-bit value is split: the low
// byte goes to the current page and the high byte to the next page 128 bytes on,
// producing a character 16 pixels tall. That is why a double-height character occupies
// two pages and only 4 rows of single-height text fit on a 64-pixel panel.
//
// Position is (row * 128) + (col * 8) with row now meaning a 16-pixel row, so the
// caller must keep row in 0-3 or the second page writes past the buffer.
//
// invert XORs with 0xffff, applied to the 16-bit value before the split.
//
// input:
//   buff - buffer to plot char into
//   chr - character (font index = chr - 32)
//   col - which column (0-15)
//   row - which double-height row (0-3)
//   invert - true to invert char
// ===========================================================================
void doubleChr(uint8_t *buff,uint8_t chr,uint8_t col,uint8_t row,bool invert) {
    uint16_t conv,fontAdder;
    uint16_t pos=(row*128)+(col*8);
    uint i,j;
    fontAdder=(chr-32)*8;
    for(j=0;j<8;j++) {
        for(i=0,conv=0;i<8;i++) conv|=((zxfont_r[fontAdder+j]&(1<<i))|((zxfont_r[fontAdder+j]&(1<<i))<<1))<<i;
        if(invert) conv^=0xffff;
        buff[j+pos]=(uint8_t)conv; // row 1
        buff[j+128+pos]=(uint8_t)(conv>>8); // row 2
    }
}
// ===========================================================================
// printMsg - draw a string into the frame buffer, clipped to 16 columns.
//
// Checks col + len <= 16 before drawing anything, so an over-long string is
// silently dropped rather than truncated - safer for the fixed message buffers,
// but callers must size them (message[17] is exactly full for "Protek/Cursor(a)").
//
// Delegates per character to doubleChr() or singleChr() depending on dW. Because
// a double-height glyph spans two pages, row must stay in 0-3 when dW is set; row 7
// would write past the buffer.
//
// input:
//   buff - buffer to plot char into
//   msg - single line string
//   row - which row (0-3 double height, 0-7 single height)
//   col - start column (0-15)
//   invert - true to invert char
//   dW - true for double height, false for single
// ===========================================================================
void printMsg(uint8_t *buff,uint8_t *msg,uint8_t row,uint8_t col,bool invert,bool dW) {
    uint len=strlen(msg);
    if(col+len<=16) {
        for(uint i=0;i<len;i++) {
            if(dW) doubleChr(buff,*msg++,i+col,row,invert);
            else singleChr(buff,*msg++,i+col,row,invert);
        }
    }
}
