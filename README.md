SeaTraffic plugin for X-Plane<sup>®</sup>
====

This [X-Plane](x-plane.com) plugin displays live ships at their real-life locations, or ferries moving along real-life routes.

The repo contains the artwork assets and the source code for the X-Plane plugin. User oriented documention is contained in the file [SeaTraffic-ReadMe.html](http://htmlpreview.github.io/?https://raw.githubusercontent.com/Marginal/SeaTraffic/master/SeaTraffic-ReadMe.html).

Building the plugin
----
The plugin requires X-Plane 11.50 or later, and version 4 of the [X-Plane plugin SDK](https://developer.x-plane.com/sdk/plugin-sdk-downloads/). It is built from the `src` directory. Specify the location of the SDK with `XPSDK=`, or unpack it alongside this repo in a folder named `XPSDK430`.

Mac universal (Apple silicon & Intel) binary:

    make -f Makefile.mac XPSDK=/path/to/SDK

Linux 64 bit binary:

    make -f Makefile.lin XPSDK=/path/to/SDK

Windows 64 bit binary, from an "x64 Native Tools" command prompt:

    nmake -f Makefile.win XPSDK=C:\path\to\SDK

Use the `install` target to also copy the plugin and its artwork into X-Plane. Specify the location of X-Plane with `XPLANE=` (escape any spaces with `\` on Mac and Linux).

On Linux the plugin loads libcurl when it runs, so this isn't needed to build it.

Live ships
----
Live ship positions come from the [Open Waters AIS API](https://openwaters.io/api/ais/), which is free for non-commercial use, and requires that its sources are credited wherever its data is shown. The plugin shows the credits in its menu and in X-Plane's map.

Open Waters [requires](https://openwaters.io/user-agent/) that apps identify themselves with a name, version, and URL or email address for their author, and will refuse those that don't from 1 February 2027. This is `LIVE_USERAGENT` in `src/seatraffic.h`. Change it if you publish your own version of the plugin.

Building the routes list
----
The routes list is built from the `SeaTraffic` directory, and requires Python 3.6 or later:

    ./buildroutes.py

This downloads the world's ferry routes from [OpenStreetMap](https://www.openstreetmap.org/), which takes a minute or two, and replaces `routes.txt`. Use `./buildroutes.py --cached` to re-build from the previous download after changing the script. `routes.csv` lists the resulting routes and the OpenStreetMap ways (`w`) and relations (`r`) that they came from.

Credits and licence
----
SeaTraffic was created by Jonathan Harris (Marginal), &copy; 2012-2015. This version is based on version 1.31 of the [original project](https://github.com/Marginal/SeaTraffic).

Modified in December 2026 by Tony Wroblewski, &copy; 2026:

- Updated for X-Plane 12, on 22 December 2026.
- Added live ships, and X-Plane's own ship models.
- Refreshed the ferry routes, and updated the script that builds them.
- New wake artwork, made from the original.

It is licensed under the [GNU LGPL v2.1](LICENSE.md), like the original. The ferry routes in `routes.txt` are &copy; OpenStreetMap contributors, licensed under the [ODbL](https://opendatacommons.org/licenses/odbl/).
