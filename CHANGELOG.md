# ZX PicoJoyM - change log

Versions
v0.1 initial release copied from v0.2 of ZX PicoJoy
v0.2 added button 3 mapping
v0.3 fixed flash so config now saves correctly
     added paging to reduce flash erase. 16 pages cycled through
     added 10second timeout to the menu if no button pressed
v0.4
     sorted out flash config (hopefully)
     added info screen to show current active joystick and button mappings
     add ability to reset the flash, hold down menu button on reset/power on for 1 second (duration of splash screen)
     add sub-menu (key select) timeout, goes back to main menu after 10 seconds
v0.5
     fixed active joystick update not resetting old active
     don't update config if activate same joystick
     multiple config (beta)
v0.6
     re-worked graphics for new UI
     complete redesign UI and button/direction assignment
     design was always intended to each button/direction to be mapped either to a key
     or to kempston, so basically they are fully interchangeable
     intial set-up only allowed this for buttons 2 & 3
     new ui allows for each button/direction to be assigned either kempston or key and
     for any button/direction to be any kempston button/direction or any key
     e.g. up joystick can be kempston right or the a key, or keep it as kempston up
     to make it easy to map kempston, sinclair or cursor/protek these are now presets
     so selecting kempston preset will auto assign all the directions and buttons 1 to 3 to kempston
     this can then be changed as required.
       sinclair 1 preset will be 9,8,6,7 and 0 for button1, not connected for the others
       sinclair 2 preset will be 4,3,1,2 and 0 for button1, not connected for the others
       protek/cursor preset will be 7,6,5,8 and 0 for button1, not connected for the others
     fixed key selector bug where bottom row of keys wasn't selectable
v0.7
     another re-design of the UI, simplified even further to hopefully be even more intuitive
     updated icon & screen graphics to make them clearer
     holding menu button for 1 second immediately enters preset menu instead of normal menu
     config menu now has a preset button so you can select a preset from there as well
     added keyboard preset
       keyboard preset will be Q,A,O,P and M for button1, not connected for the others
     completely removed BT options till they are ready, this also removes the activate option
       as not required. Will probably split the build
     hide save & delete icon if preset selected
     bug - configs are not working, all the same
     active config written to after any change, config icon updated to reflect that it has been changed
     but not saved, preset icons also have this but cannot be saved unless copied to a numbered config
     bug: preset doesn't reset altered state
v0.8
     fixed bug kempston double jump in some games
           due to ghosting of preivous input, fix was to add a loop in the PIO to read joystick
           and output till no longer required, rather than do it once
           also continually monitor joystick rather than just on address reads
v0.9
    keyboard now works in JSW & Manic Miner, added multiple row scan
v1.0
    big tidy up of PIO, Kempston now works off DMA instead of manual read
    add 50msec wait on keypresses to help with button bounce#
    you can now enter the preset menu from most screens by holding the menu button down
      doesn't work in the config or key selectors, config has a button to do it anyway
    debug page added, press and hold enter on the info screen
v1.1
     big tidy up and bug fixes (kempston up mapping issue, flash config not saving issue)
     improve annotation before release to GitHub
TO-DO
     kempston floats in menu
