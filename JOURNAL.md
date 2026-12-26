---
title: "Rasenpflege Leichtgemacht - Microclimate OS"
author: "Wankabakov"
description: "Building an automated lawn monitoring system using sensors, Raspberry Pi, ESP32, and LoRaWAN telemetry."
created_at: "2026-10-01"
---

# October 01: Starting the lawn care project with basic sensors

So, the whole idea started because maintaining a proper lawn is actually painful without data. Today I decided to build a monitoring system. Hooked up some super cheap analog soil moisture sensors and a basic temperature sensor to an Arduino. Plugged everything into the breadboard and started reading raw ADC values. Total disaster — the cheap metal probes started oxidizing almost immediately in the damp dirt, LOL. But hey, it’s a start for the lawn care tracker! 
<img width="3072" height="2416" alt="IMG_20260213_165951229_MFNR" src="https://github.com/user-attachments/assets/e036ffe5-2536-4d09-9831-0aba62a59ebd" />


**Total time spent: 6 hours**

# October 04: Setting up the Raspberry Pi local server

Realized that just reading sensor values on an Arduino isn't enough; we need a proper backend to store historical data about the lawn conditions. Set up an old Raspberry Pi with a Python Flask server and a local SQLite database.
<img width="4080" height="3072" alt="IMG_20260830_161552751_MFNR" src="https://github.com/user-attachments/assets/8bdb8ffa-aa30-42d5-9549-0a453bcefd2f" />

Spent half the day fighting with Linux network configurations, static IPs, and router settings so the microcontroller could actually talk to the Pi over local Wi-Fi without dropping packets every five minutes. 

**Total time spent: 8 hours**

# October 08: Adding an Infrared (IR) sensor for surface turf temperature

Soil temperature alone doesn't tell the whole story about grass health, so today we integrated an AS7263 (NIR) infrared thermal sensor to measure the surface temperature of the lawn without physical contact. Naturally, I ran straight into I2C address conflicts with the existing hardware setup. Spent hours staring at the serial monitor while the code froze completely. Added proper pull-up resistors and tweaked the code until the IR sensor finally behaved.

<img width="3000" height="1992" alt="circuit_image(1)" src="https://github.com/user-attachments/assets/8911daad-511b-4b16-a298-9c69b31e9574" />

**Total time spent: 7 hours**

# October 12: Moving away from Arduino & Pi to the ESP32

Big realization today: an Arduino combined with a running Raspberry Pi server eats way too much power to be a practical, standalone garden node out in the yard. Switched the main brain over to an ESP32 because of its deep sleep features. Had to rewrite a massive chunk of the sensor acquisition code into MicroPython. Spent hours debugging deep sleep wake-up timers because the board refused to wake up properly when triggered by the sensor interrupts. Classic embedded dev pain , lol.
<img width="1600" height="1204" alt="grafik" src="https://github.com/user-attachments/assets/b33b4bb3-ce03-4761-af99-072470b2dc95" />


**Total time spent: 9 hours**

# October 15: Upgrading to LoRaWAN with the LA66 module

Wi-Fi coverage in the middle of the garden is absolute garbage, so local Wi-Fi was out of the question. Decided to jump straight to LoRaWAN using an LA66 module. Wired up ESP32 GPIO 17 (TX) to LA66 RX (Pin 11) and GPIO 16 (RX) to LA66 TX (Pin 10), plus 3V3 and GND power lines. Spent ages digging through obscure datasheets trying to figure out the right AT commands. Accidentally swapped RX and TX on the first try, meaning nothing transmitted at all for two hours until I noticed the mistake.Well, the problem in the end was simply that I’d wired it up wrong and hadn’t spotted it straight away; at first I thought it must be down to the COD, but I’d actually used pin 12 instead of pin 11 .
<img width="1600" height="1204" alt="grafik" src="https://github.com/user-attachments/assets/872e42de-cc1e-48e3-bd5d-44921fc04770" />

**Total time spent: 7 hours**

# October 18: 3D printing a weatherproof lawn case

Leaving exposed electronics out in the grass is a great way to destroy a project instantly. Spent the day designing a custom weatherproof enclosure in CAD to safely house the ESP32, the LA66 module, the BME280 sensor, the IR sensor, and the battery pack. The first 3D print failed midway because the bed adhesion let go (pain). Second print worked, but stuffing all the wiring, antennas, and batteries inside without snapping any jumper wires felt like playing high-stakes, stressful Tetris.
<img width="1600" height="900" alt="grafik" src="https://github.com/user-attachments/assets/453f72a5-1928-41f2-ad67-f4d83b509b03" />

![3D Printed Case](case.jpg)

**Total time spent: 6 hours**

# November 05: Pushing telemetry data to loramint.de dashboard

Final stretch for the lawn care system! Connected the node to the `loramint.de` platform to visualize all the microclimate telemetry live. Wrote custom payload formatting scripts to translate raw LoRaWAN byte arrays into actual human-readable temperature, humidity, and soil metrics. Debugged some packet loss issues out in the yard. Seeing the actual live grass data plotting smoothly on the web dashboard made all the debugging hours totally worth it!
<img width="758" height="428" alt="Bildschirmfoto_2026-12-26_01-06-14" src="https://github.com/user-attachments/assets/cd290320-073f-4372-a0f8-0ce33169202b" />


**Total time spent: 5 hours**

# November 25: Porting moisture tests & drafting the combined ESP32-S3 Arduino sketch

Reviewed the classic ESP32 moisture test setup (ADC1 pins like `GPIO 34`, switched `VCC` on `GPIO 25` to reduce probe corrosion) and merged the camera, servo flap, white LED, moisture sensors, and Wi-Fi multipart upload into a single Arduino IDE sketch for the ESP32-S3.

* Configured the sketch for `ESP32S3 Dev Module` with **OPI PSRAM** and **16 MB Flash**, using `PIXFORMAT_RGB565` at `FRAMESIZE_QVGA` (320 × 240) and `frame2jpg` instead of direct sensor JPEG output.
* Added switched moisture sampling (`PIN_MOIST_VCC` on `GPIO 47`, `GPIO 1` and `GPIO 2` as ADC1 inputs), RGB565 average/green-share/ExG calculations, and LEDC PWM control for the servo flap (`GPIO 14`).
* Scheduled the cycle around `10 min` moisture checks, `30 min` camera runs (close flap → `30 s` wait → white LED + discard frames → capture → `8 s` wait → open flap), and HTTP multipart upload to the Raspberry Pi server.
  <img width="1600" height="1204" alt="WhatsApp Image 2026-12-26 at 00 50 57 (1)" src="https://github.com/user-attachments/assets/6f1965a6-5efe-4015-85ae-89ed939ee272" />


# December 2026 (Pre-trial & hardware hardening — exact day logs not yet split in chat export)

## Camera & color-pipeline cleanup

Switched the firmware evaluation toward green share, **ExG**, and circular mean hue while ignoring dark pixels, and noted the white-balance tint (`Sonnig` / warm room light) plus red status LEDs on the soil modules causing color casts.

## Flap mechanics, I2C bus, and pin boundaries

Moved from the early EMAX servo prototype toward a DC gear motor with spool/counterweight, **L298N** (`IN1` `GPIO 14`, `IN2` `GPIO 21`, `ENA` `GPIO 42`), separate **LM2596** supply, and **PCF8574** limit switches (`0x20` on `GPIO 4`/`GPIO 5`), keeping camera (`4`–`13`, `15`–`18`), 1-bit SD (`38`–`40`), Octal-PSRAM (`35`–`37`), flash (`26`–`32`), USB (`19`–`20`), UART (`43`–`44`), and strapping pins off limits.
<img width="1600" height="1204" alt="WhatsApp Image 2026-12-26 at 00 50 57" src="https://github.com/user-attachments/assets/f9633de6-6036-441a-b09e-58efe542706e" />

## Pi dashboard, SD backup & pre-trial checklist

Wired the station to the Flask/SQLite server (`http://192.168.0.199:8080`, CSV exports, dark mode) and queued the pre-two-week-trial fixes: moving sensor 2 from `GPIO 2` (`IO2` LED load) to `GPIO 3` (`SOIL2=3`), running the PCF8574 from `3V3` after checking pull-ups, verifying `.sent` SD backups, and confirming flap end-stop behavior.
<img width="1127" height="702" alt="Bildschirmfoto_2026-12-26_01-18-07" src="https://github.com/user-attachments/assets/a30598ee-27f7-41ff-a335-b130dd7d9a57" />
<img width="1170" height="696" alt="Bildschirmfoto_2026-12-26_01-18-29" src="https://github.com/user-attachments/assets/e990df9d-4484-4673-9046-6992603e45d1" />
