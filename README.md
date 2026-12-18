# R Weather

[English](README.md) | [한국어](README.ko.md) | [日本語](README.ja.md)

A Deskbar tray weather item for Haiku OS. It shows the current weather and
temperature next to the clock; click it for details and a short forecast.

- **Offline:** the last forecast is kept in `~/config/settings/RWeather_cache`.
  It shows up at once when the item starts, and when the network cannot be
  reached it stays on, marked with its age ("Updated 3 h ago, offline").
- **On battery:** it refreshes every hour instead of every 15 minutes, and
  goes back to 15 minutes on AC power (no battery counts as AC).
- **Next 24 hours:** the menu has a small graph of the temperature (line) and
  the chance of precipitation (bars), hour by hour.
- **Weather alerts (South Korea):** warnings of the Korea Meteorological
  Administration (heavy rain, heat wave, typhoon and so on) in force in the
  place's province put a red mark on the tray icon, are listed in the menu and
  are announced once each with a notification. The item fetches the national
  list and picks the province itself, so the request carries no location.
  For other places there is no keyless source, and the menu says that alerts
  are not available there.

![R Weather in the Deskbar tray](docs/deskbar-tray.png)

## Install with pkgman

| Haiku | Add the repository |
| --- | --- |
| 32-bit x86 (x86_gcc2) | `pkgman add-repo https://pkgman.rainygirl.com/x86_gcc2` |
| x86_64 | `pkgman add-repo https://pkgman.rainygirl.com/x86_64` |
| arm64 | `pkgman add-repo http://pkgman.rainygirl.com/arm64` |

```sh
pkgman install rweather
rweather            # adds the item to the tray; it comes back after a reboot
```

To take it out of the tray: `rweather --remove`.

If `pkgman add-repo` fails with `Operation not supported`, the network kit of
that image has no TLS; use `http://` instead of `https://`.

Or with one command, which picks the repository for the architecture by itself ([how it works](https://github.com/rainygirl/renkuos-rappmarket#install-with-one-command)):

```sh
curl -fsSL https://raw.githubusercontent.com/rainygirl/renkuos-rappmarket/main/install.sh | sh -s -- rweather
```

## Install from source

On the Haiku machine:

```sh
make deploy         # builds, copies to ~/config/non-packaged/bin and adds it to the tray
```

Change the location from the item's menu (**Location...**). Weather data by
[Open-Meteo.com](https://open-meteo.com) (CC BY 4.0). Weather alerts: Korea
Meteorological Administration ([weather.go.kr](https://www.weather.go.kr)).

## AI disclosure

Parts of R Weather were developed with the assistance of AI coding tools
(Anthropic's Claude). All code has been reviewed and tested by the author.

## License

MIT.
