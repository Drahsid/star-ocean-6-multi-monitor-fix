# STAR OCEAN 6 Multi-Monitor Fix

This is a small `dxgi.dll` proxy for `STAR OCEAN THE DIVINE FORCE` which fixes a startup crash when there are multiple monitors.

## Install

Copy the built `dxgi.dll` into the same directory as `SO6.exe`,

Then launch the game normally through Steam or by running `SO6.exe`.

## Uninstall

Delete the proxy DLL from the game directory.

## How It Works

The proxy exports the DXGI entry points used by the game and forwards them to the real system DLL from `C:\Windows\System32\dxgi.dll`.

During `DLL_PROCESS_ATTACH`, it patches the main executable's imported `USER32.dll` monitor functions:
- `EnumDisplayMonitors`
- `GetMonitorInfoA`
- `MonitorFromWindow`
- `GetSystemMetrics`

The replacement functions report only the primary monitor and primary virtual
screen dimensions.
