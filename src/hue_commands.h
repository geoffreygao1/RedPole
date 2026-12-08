#ifndef HUE_COMMANDS_H
#define HUE_COMMANDS_H

#include <Arduino.h>

// Handles the serial setup commands:
//   wifi                     join with the saved (or private-default) login
//   wifi <ssid> <password>   save a new login and join (waits up to 15 s)
//   wifi clear               forget the saved login (private defaults apply again)
//   hue ip <addr>            save the bridge's address
//   hue pair                 find the bridge, wait for its link button, save the key
//   hue lights               list the bridge's lights (saved ones marked *)
//   hue add <n> / remove <n> edit the saved light list
//   hue status               show Wi-Fi, bridge, key (masked), lights, free heap
//   hue forget               clear the bridge key and the light list (not the Wi-Fi)
//   hue selftest             run the on-device self-test of the pure logic
// originalLine must keep its original case (an SSID or password is case
// sensitive); the verbs are matched case-insensitively. Returns true if the
// line was a "wifi" or "hue" command (even a malformed one, which prints
// usage), false if the caller should try its other commands.
bool handleHueCommand(const String& originalLine);

#endif
