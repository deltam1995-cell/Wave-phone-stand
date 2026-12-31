# Wave – wireless charging phone stand with battery display

A 3D printed phone stand with a round Qi charger and a Waveshare ESP32-C6-LCD-1.47 display that shows the phone's battery level with an animated robot.

![Render of the stand](images/render.png)

![Display animation (simulated)](images/display.gif)

## Setup

1. Install the Arduino IDE, the **esp32 by Espressif Systems** board package (tested with 3.3.12) and the **GFX Library for Arduino** library.
2. Open `wave_stand/wave_stand.ino`.
3. Enter your Wi-Fi details (2.4 GHz network):

```cpp
const char *WIFI_SSID = "IME_MREZE";   // your network name
const char *WIFI_PASS = "LOZINKA";     // your password
```

4. Board: **ESP32C6 Dev Module**. Partition Scheme: **Huge APP (3MB No OTA/1MB SPIFFS)**.
5. Upload. The display shows its IP address.

**Never commit your real Wi-Fi password.**

## Phone (MacroDroid, Android)

| Trigger | HTTP GET request |
|---|---|
| Power connected | `http://IP/battery?p={battery}&c=1` |
| Power disconnected | `http://IP/battery?p={battery}&c=0` |

Also send the matching request every minute while connected or disconnected, so a missed event is corrected. Reserve the IP address in your router.

The stand accepts these requests from anyone on the same network, without a password. Use it only on your home network.

## Assembly

See [docs/Wave_assembly_guide.pdf](docs/Wave_assembly_guide.pdf). Print files are on MakerWorld.

## Notes

Designed with AI assistance, printed and tested by the maker. Hobby project without safety certification; have someone qualified check it before use.

Text on the display uses glyphs rendered from the Poppins font (SIL Open Font License 1.1).
