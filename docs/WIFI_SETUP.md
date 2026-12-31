# Wi-Fi Setup

- **Ethernet first:** with an Ethernet cable plugged in, the miner gets its IP by DHCP automatically, skips Wi-Fi setup and displays its dashboard IP and QR code for 2 minutes.
- **Two-step QR setup:** without Ethernet or saved Wi-Fi, the miner broadcasts an open setup network `Costean_XXXX` (last 4 characters of its MAC address). Step 1 shows one large QR code to join the network. As soon as your phone receives a DHCP lease, the screen switches to Step 2 with a large QR code that opens the setup page (`http://192.168.4.1`). If the phone disconnects, it returns to Step 1. Most phones also open the setup page automatically via captive-portal detection.
- **Scoped access:** clients on the setup network can only reach the Wi-Fi setup endpoints, so nearby devices cannot alter pools, tuning or power.
- **Reset button:** a short press of the reset button reopens Wi-Fi setup at any time and **never** factory resets the miner. A **Setup Wi-Fi** card is also available on the Network tab.

<p>
  <img src="images/lcd-setup1.png" alt="Wi-Fi setup step 1 — join network QR" width="180">
  <img src="images/lcd-setup2.png" alt="Wi-Fi setup step 2 — open setup page QR" width="180">
</p>

*Wi-Fi setup screens (example data).*

## Joining without a QR code

Join the open network `Costean_XXXX` from your phone's Wi-Fi list and open `http://192.168.4.1`. Choose your Wi-Fi network, enter its password and save.

The setup network closes when the miner joins your Wi-Fi. If Ethernet or Wi-Fi already reaches the miner, it also closes automatically after 15 minutes.

## Network tools

- Live Ethernet and Wi-Fi status, with DHCP or static IP settings for each interface. Static fields lock while DHCP is selected.
- Wi-Fi scan sorted by signal strength; select a network to fill in its name.
- Per-pool latency with sparklines. The dashboard colors latency green below 300 ms, orange from 300 to 999 ms, and red at 1 second or more. In split mode the dashboard color follows the main pool.
- Connection tests for every saved pool slot, run on a separate connection without interrupting mining.
- One-hour Wi-Fi signal and latency graphs, traffic counters and reconnect history.
- Two NTP servers and a time zone setting, including daylight-saving rules and custom POSIX time zones.

![Network status — example data](images/web-network.png)

[Back to README](../README.md)
