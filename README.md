# CYD Internet Radio

Internet radio for the ESP32-2432S028R (Cheap Yellow Display) with an ST7789
display. It adds a touch-controlled graphical interface to the
[Simplest Internet Radio](https://github.com/Carlo47/CYD_Simplest_InternetRadio).

### Graphical User Interface
The user interface should offer the following options:
- Display time and date
- Display the WiFi IP address
- Display metadata such as composer and music title
- Display station number and name
- Volume adjustment via slider
- Navigation through the predefined station list
- Saving and recalling the preferred station and volume
- Saving a screenshot to SD card by touching the station number

### Loading stations from a microSD card

Copy the project's [`stations.txt`](./stations.txt) to the root of the card.
Edit it to customize the station list. Use one station per line, with the
station name and HTTP(S) stream URL separated by a pipe (`|`):

```text
# Station name|stream URL
MDR-Klassik|http://mdr-284350-0.cast.mdr.de/mdr/284350/0/mp3/high/stream.mp3
SRF1 AG-SO|http://stream.srg-ssr.ch/m/regi_ag_so/mp3_128
```

Blank lines and lines beginning with `#` are ignored. The list is read at
startup, and its order determines the station numbers. Invalid entries are
skipped. The built-in list is used if the card or file is unavailable, the file
contains no valid stations, or the file exceeds either limit: 64 stations or
4 KB. The SD card shares pins with the touch controller, so the file is read
before touch polling starts.
