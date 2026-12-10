# Charging Policies

This document describes how the EC arbitrates system input power across charging
ports and suppliers: classifying attached sources, selecting the single active
charge port, and preventing brownouts during early boot or battery disconnection.

For companion charging and power policies, see:

*   [Charge Port Overrides and Dual-Role Swaps](./charge_port_overrides.md) for
    explicit port overrides, delayed USB-PD role swaps, and displaced DRP swaps.
*   [Input Current Limits, Ramping, and Host Reporting](./charge_current_limits.md)
    for input current ceilings, ramping, USB-PD renegotiation, and OS reporting.
*   [AP Power-On Prevention Policies](./power_on_policies.md) for battery,
    thermal, and external power checks required before the AP may boot.
*   [USB-A and USB-C Policies for Sourcing Power](./usb_power.md) for USB source
    current budgeting.
*   [Configuring the EC for Low-Battery Startup](./low_battery_startup.md) for
    low-battery startup tuning and configuration.
*   [Zephyr EC Charger](./zephyr/zephyr_charger.md) for charger IC
    configuration.

[TOC]

## Terminology

*   **Dedicated Charge Port**: A non-USB-C, power-sink-only physical connector
    built solely for charging the device (for example, a barrel-jack DC power
    connector, wireless charging receiver, or dedicated dock power input).
    Unlike a USB-C port, a dedicated charge port cannot source power to external
    devices or negotiate USB Power Delivery (PD) contracts.
*   **Dedicated Power Source vs. Dual-Role Partner (DRP)**: On a USB-C port, an
    attached power provider is classified by whether the system should
    automatically charge from it:
    *   **Dedicated (robust) power source**: A wall AC adapter, high-power dock,
        or large power bank that can reliably power the system. A USB-PD partner
        is classified as a dedicated power source if it can provide at least
        **27 W**, or if its 5 V fixed supply indicates it is not dual-role or
        advertises unconstrained power. Non-USB-C dedicated charge ports are
        always classified as dedicated power sources.
    *   **Dual-role (weak) power source**: A dual-role partner such as a
        smartphone, another laptop, or a small battery bank that does not meet
        the dedicated power source criteria. By default, ChromeOS avoids
        automatically draining these devices unless the user explicitly opts in.
*   **Charge Supplier**: A detection mechanism that reports available input
    voltage and current on a port (such as a dedicated charge port, USB-PD
    negotiation, USB Type-C CC resistor advertisement, BC1.2/proprietary
    detection, or VBUS presence). A single USB-C port can have multiple
    suppliers reporting at the same time.
*   **Active Charge Port**: The single port currently enabled to draw external
    power into the system's charging circuitry. Only one port actively charges
    the device at any given time.

## Startup Initialization and Seeding

### Waiting for Initial Port State

At boot, charge manager does not switch ports or reprogram input limits until
every populated port and every applicable charge supplier has reported an
initial voltage and current (including zero when nothing is attached). This
ensures the system never switches away from or disables its initial power source
before knowing what is connected across all ports.

*   On boards with a **dedicated charge port**, USB-C/BC1.2 suppliers are not
    expected on the dedicated port and start at zero; likewise, the dedicated
    supplier is not expected on USB-C ports and starts at zero. Board detection
    only needs to report the dedicated port's power state.
*   On systems using an autonomous USB-C Power Delivery Controller (PDC), the
    active boot charge port and supplier may be pre-seeded during early boot so
    that a dead-battery or batteryless system keeps drawing power from the port
    that booted it without triggering an unnecessary port switch.
*   On product SKUs that populate fewer USB-C ports than the board family's
    maximum port count, unpopulated ports are ignored during initialization,
    seeding, and selection, and are always reported to the host as disconnected.

## Supplier Classification and Priority

A single port may detect power through multiple mechanisms simultaneously (for
example, USB Type-C CC resistors, BC1.2, and USB-PD). Suppliers are ranked from
highest to lowest priority as follows (individual boards may customize these
priorities when hardware requires it):

| Priority | Supplier Type | Rationale |
| :---: | :--- | :--- |
| 0 (Highest) | Dedicated charge port | Always prefer a dedicated barrel-jack or fixed DC input when present. |
| 1 | USB Power Delivery (PD) | Highest power potential and active digital contract negotiation. |
| 2 | USB Type-C (1.5 A or 3.0 A) and Debug Accessory Mode (DTS) | Standard USB Type-C analog current advertisements of 1.5 A and above. |
| 3 | BC1.2 (DCP, CDP, SDP) and proprietary USB chargers | Preferred over low-current USB Type-C defaults per USB Type-C 1.3 Table 4-17 (legacy; typically not used on new projects). |
| 4 (Lowest) | USB Type-C (< 1.5 A), other, and VBUS-only | Fallback low-current USB Type-C and basic VBUS presence detection. |

This ordering follows USB Type-C Specification 1.3 Table 4-17 precedence:
`Type-C (3.0 A / 1.5 A) > BC1.2 > Type-C (< 1.5 A)`. Note that BC1.2 support is
typically not used on new ChromeOS projects, which rely on USB Type-C CC
advertisements and USB-PD.

### Type-C Mutual Exclusion and Debug Accessory Cap

*   The USB Type-C analog supplier tiers (1.5 A / 3.0 A, Debug Accessory Mode,
    and under-1.5 A) are mutually exclusive on a given port: updating one clears
    the others so stale advertisements cannot win selection.
*   Debug Accessory Mode (DTS) sources (such as SuzyQ debug cables) may
    advertise more current than they can safely deliver. On boards without
    software or hardware input current ramping, DTS sources are capped at
    **500 mA** to reduce the risk of adapter overcurrent or brownout.

## Active Charge Port Selection Policy

Whenever available power, dual-role status, or override state changes, charge
manager evaluates all populated ports and suppliers using the decision flow
below:

![Active Charge Port Selection Policy](images/charging_port_selection.png "Active Charge Port Selection Policy")

Before evaluating candidate ports, charge manager checks two early gates:

*   **Initial Seeding Gate**: If any populated port or applicable supplier has
    not yet reported its initial state, charge manager returns without switching
    the boot port and re-evaluates on each subsequent port or supplier report
    until all populated ports are seeded.
*   **Explicit "Do Not Charge" Override**: If the host or user has disabled
    charging across all ports, charge manager selects no charging port and skips
    candidate evaluation.

Otherwise, candidate ports and suppliers are evaluated using the following seven
ordered stages:

1.  **Available Power Filter**: Ignore unpopulated ports and any supplier
    reporting zero current or zero voltage.
2.  **Explicit Port Override**: If the host or user has overridden charging to a
    specific port and that port has available power, consider only suppliers on
    that overridden port.
3.  **Dual-Role (DRP) Partner Exclusion**: Skip ports attached to a dual-role
    (weak) partner or a partner whose dual-role capability is unknown, unless at
    least one of the following applies:
    *   The board is configured to allow automatic charging from any dual-role
        partner regardless of wattage.
    *   The port is the explicitly overridden charge port.
    *   The EC is running a locked read-only (RO) firmware image, where USB-PD
        communication is disabled and dual-role capability cannot be determined.
    *   Charge manager is still in [Boot Safe Mode](#boot-safe-mode).
4.  **Minimum Charger Voltage Filter (Optional)**: On boards using a Hybrid
    Power Boost (buck-only) charger that cannot boost low input voltages, skip
    any supplier whose voltage is below the charger's minimum required charging
    voltage. If at least one otherwise-eligible adapter is rejected solely for
    insufficient voltage and no other port can charge the system, flag an
    insufficient adapter condition so the system can alert the user.
5.  **Candidate Power Calculation**: Evaluate each eligible supplier's power as
    `voltage * current`. On PDC-managed USB-C ports, use the greater of the
    currently negotiated contract power and the partner's best advertised source
    capability, so a port that temporarily negotiated a lower dead-battery
    contract is not outranked by a weaker source.
6.  **Dynamic Power Selection — DPS (Optional)**: When DPS is enabled and no
    port override is active, defer USB-PD port selection to DPS.
7.  **Supplier Priority, Power, and Hysteresis**:
    *   Prefer the supplier with the higher priority tier.
    *   If priority tiers are tied, prefer the candidate with higher available
        power.
    *   If priority and power are tied, keep the currently active charge port to
        avoid unnecessary port switching.

### Sticky Port When Battery Is Disconnected or Cut Off

On battery-equipped systems, if the battery is absent, its presence cannot be
confirmed, or it is in cut-off mode, switching away from an active charging port
risks dropping system power and browning out the device. Under these conditions,
if a charge port is already active, charge manager retains that active port even
if a higher-priority or higher-power source appears on another port.

The active supplier on that port is also retained as long as it still reports
non-zero current or voltage. If the active supplier drops to zero (for example,
during a PDC source-capabilities reset), charge manager allows falling back to
another available supplier on the same port.

### Hardware Rejection Fallback and Multi-Charger Switching

*   If the board or charger hardware rejects enabling the newly selected port,
    charge manager clears all available suppliers on that rejected port and
    re-runs selection until a port is accepted. Disabling charging (selecting no
    port) is required to always succeed.
*   On One-Charger-Per-Port (OCPC) systems with a separate charger IC per USB-C
    port, charge manager selects the new active charger chip and resets the OCPC
    control state before switching the active charge port to prevent current
    spikes.

## Boot Safe Mode

When booting with a dead, deeply discharged, or missing battery, cutting off the
initial power input or lowering its current limit can immediately brown out the
system. To prevent this, charge manager starts in **Boot Safe Mode** on systems
that enable it.

While in safe mode:

1.  **All ports are treated as dedicated power sources** for port selection, so
    even a weak dual-role source can keep the system alive during boot.
2.  **Input current ceilings are ignored**, preventing current limit drops
    during USB-PD voltage transitions.
3.  **Charging is never disabled**: if selection would otherwise pick no
    charging port, charge manager leaves the power-on default sink path intact.

### Leaving Safe Mode

Once a connected battery reaches the safe-mode exit threshold (default **2%
state of charge**) and appears reliably connected, the charging subsystem
instructs charge manager to leave safe mode. Before switching to normal policy
rules, charge manager waits a configurable settling delay (default **500 ms**)
to guard against inaccurate initial fuel-gauge readings that could falsely
indicate sufficient battery charge and cut off the input FETs prematurely. Once
safe mode exits, charge manager immediately re-evaluates port selection and
current limits under normal rules.

Systems operating without a battery never exit safe mode.

## Example Policy Scenario

### Multiple Wall Adapters and Hysteresis

Assume a Chromebook with two USB-C ports (`C0`, `C1`) and an optional dedicated
barrel-jack port (`DC`):

1.  **Plug a 45 W USB-PD charger into `C0`**:
    *   `C0` becomes the active charge port.
2.  **Plug a second 45 W USB-PD charger into `C1`**:
    *   Priority (USB-PD) and power (45 W) are tied. Active-port hysteresis
        keeps `C0` active and leaves `C1` as a connected, non-charging sink at
        standby voltage.
3.  **Replace `C1` with a 65 W USB-PD charger**:
    *   Priority is tied (USB-PD), but `C1` offers higher power (65 W > 45 W).
        Charge manager switches active charging to `C1`, renegotiates `C1` to
        65 W, and steps `C0` down to standby.
4.  **Plug a 45 W adapter into the dedicated barrel-jack port (`DC`)**:
    *   The dedicated charge port has higher priority than USB-PD (priority 0 vs
        1), so charge manager switches active charging to `DC` and steps `C1`
        down to standby.
