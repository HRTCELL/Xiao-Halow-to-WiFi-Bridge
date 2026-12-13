# XIAO C6 OpenMANET mesh application

See the port instructions in the published bundle's README.md, copied to
`C6-PORT.md` at the root of the prepared Rimba checkout.

Automatic mesh startup is enabled. USB `stop` persists a pause across resets;
`start` clears it. Diagnostics remain paused after reset. The Wi-Fi AP requires
valid saved credentials. Connect to the AP and open [the settings page](http://192.168.4.1)
to configure the bridge before upstream DHCP completes.
This application is experimental; complete PMF and independent on-air parity
remain unverified.
