# Charge Port Overrides and Dual-Role Swaps

This document describes how the EC handles user and host charge port overrides,
delayed USB-PD power role swaps when overriding to a dual-role partner, and
automatic power role swaps on displaced dual-role ports.

For related charging and power policies, see:

*   [Charging Policies](./charging_policies.md) for supplier priority, active
    charge port selection, and Boot Safe Mode.
*   [Input Current Limits, Ramping, and Host Reporting](./charge_current_limits.md)
    for charger input current ceilings, ramping, and host power reporting.

[TOC]

## Automatic Power Swap on Displaced Dual-Role Ports

If the device is currently charging from a dual-role USB-C partner (for example,
via user override) and switches to a different active charge port, charge
manager automatically requests a USB-PD power role swap on the displaced port so
the ChromeOS device resumes sourcing power to that peripheral.

## Charge Port Overrides

The user or host OS can override automatic port selection via host power
management commands, UCSI Set Sink Path requests, or the EC console. Three
override modes are supported:

*   **Force a specific port**: Charge from the requested port whenever power is
    available on it, even if it is a dual-role partner or lower power than
    another connected charger.
*   **Automatic selection (override off)**: Return to normal priority and power
    selection.
*   **Do not charge**: Disable charging on all ports (for example, for testing
    or explicit battery discharge).

![Charge Port Override State Machine](images/charging_override_states.png "Charge Port Override and Delayed Power Swap State Machine")

### Overriding to a Dual-Role Port Currently Acting as Source

If the requested override port is currently sourcing power to a dual-role
partner:

1.  Charge manager requests a USB-PD power role swap on that port and records a
    pending delayed override with a swap timeout covering USB-PD source
    recovery, turn-on, and safe-0V windows plus a 500 ms margin.
2.  If the partner transitions to sourcing and presents non-zero charge before
    the deadline, the port becomes the active override port.
3.  If the swap times out, the pending override is cancelled and the host is
    notified of a power state change.
4.  While a delayed override swap is in progress, any new override request is
    rejected as busy so the system does not leave an in-flight role swap in an
    inconsistent state.
5.  Requesting an override on a disconnected port or a sourcing port whose
    partner is not dual-role is rejected as invalid.

### Automatic Clearing of Overrides

A specific-port override is automatically cleared back to automatic selection
when:

*   A new dedicated power source is plugged into a *different* port (or *any*
    charger is plugged into a different port on boards configured to charge
    automatically from dual-role partners). Any pending delayed override is also
    cancelled.
*   The overridden port loses available power (unplugged) or is rejected by the
    board hardware.

The "do not charge" override is never cleared automatically by plug/unplug
events; it remains active until explicitly cleared by the host or console.

## Example Policy Scenario

### Dual-Role Phone, User Override, and Wall Adapter Plug-In

Assume a Chromebook with two USB-C ports (`C0`, `C1`), a charged battery (out of
[Boot Safe Mode](./charging_policies.md#boot-safe-mode)), and default policy (no
automatic DRP charging):

1.  **Plug a 15 W dual-role smartphone into `C0`**:
    *   Even if the phone initially acts as a source, it offers less than 27 W
        and is dual-role, so charge manager excludes `C0` from automatic
        charging. The Chromebook does not charge from the phone.
2.  **User selects "Charge from `C0`" in the OS UI**:
    *   An explicit port override is set for `C0`. If the Chromebook is
        currently sourcing power to the phone, charge manager requests a power
        role swap and waits up to the swap timeout; once the phone sources
        power, `C0` becomes the active charging port.
3.  **Plug a 65 W USB-PD wall adapter into `C1`**:
    *   Because a dedicated power source was plugged into a different port, the
        explicit override on `C0` is automatically cleared.
    *   Charge manager selects `C1` (65 W dedicated USB-PD source) as the active
        charge port and automatically requests a power role swap on displaced
        dual-role port `C0` so the Chromebook resumes charging the phone.
