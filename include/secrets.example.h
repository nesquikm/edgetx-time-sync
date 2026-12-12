// Copy this file to include/secrets.h (git-ignored) and fill it in.
// It is OPTIONAL: without it, use the Wi-Fi setup portal instead (README).
//
// Networks are tried in THIS order (top first), before any saved through the
// setup portal; signal strength doesn't matter. Tip: add your phone's
// hotspot last, then "hotspot on + radio on" syncs the clock anywhere.
#pragma once

#define TSYNC_WIFI_NETWORKS          \
  {                                  \
    {"home-network", "home-password"}, \
    {"phone-hotspot", "hotspot-password"}, \
  }

// Optional: password for the setup portal's access point (8-63 characters).
// Without it, the first portal session asks you to choose one.
// #define TSYNC_PORTAL_PASSWORD "choose-a-password"
