# Input Current Limits, Ramping, and Host Reporting

This document describes how the EC computes and programs charger input current
limits once an active charge port is selected, coordinates USB-PD contract
renegotiation, and reports debounced power status to the host OS.

For related charging and power policies, see:

*   [Charging Policies](./charging_policies.md) for supplier priority, active
    charge port selection, and Boot Safe Mode.
*   [Charge Port Overrides and Dual-Role Swaps](./charge_port_overrides.md) for
    explicit port overrides and delayed USB-PD power role swaps.
*   [USB-A and USB-C Policies for Sourcing Power](./usb_power.md) for USB source
    current budgeting.

[TOC]

## Terminology

*   **Input Current Ceiling**: A temporary upper bound on the current drawn from
    a port (for example, during a USB-PD voltage transition or when throttled by
    the OS). Ceilings limit current draw without changing which port is
    selected.

## Input Current Limits, Ceilings, and Ramping

Once an active charge port and supplier are selected, the effective input
current limit programmed to the charger IC follows the flow below:

![Input Current Limit and Ceiling Flow](images/charging_current_limit.png "Input Current Limit and Ceiling Flow")

### Multi-Requestor Input Current Ceilings

Both the USB-PD subsystem and the host OS can independently apply an input
current ceiling on a port without affecting port selection. Outside of
[Boot Safe Mode](./charging_policies.md#boot-safe-mode), the programmed input
current limit is the minimum of the supplier's uncapped current and all active
ceilings for that port.

### Immediate Ceiling Enforcement for USB-PD Transitions

When USB-PD needs to lower current draw immediately on the active port (such as
before a voltage transition or hard reset), charge manager enforces the lower
ceiling synchronously rather than waiting for deferred port re-evaluation. When
out of safe mode and lowering the active port's current limit:

*   If the ceiling is dropped to **0 mA** on a board with a USB-C Power Path
    Controller (PPC), the sink power path is disabled immediately.
*   The reduced charger input current limit is applied immediately.

### Host External Power Limits

When external power limiting is supported on a board, the host OS (or EC
console) may impose an input current ceiling and a USB-PD maximum voltage limit
across all USB-C ports (for example, for thermal or system power management).

To prevent stale OS limits from stranding the system at low power, all host
external power limits are automatically cleared whenever the system leaves the
active (S0) power state (suspend or shutdown).

### Default Limit, Minimum Limit, and Safety Derating

*   **No active supplier**: When no charging supplier is active, input current
    falls back to the board's default input current limit (typically **512 mA**
    so low-current USB ports are not browned out during attachment).
*   **Safety derating**: Programmed charger input current limits are derated by
    a board-configurable percentage (default **5%**) to prevent adapter
    overcurrent trips during fast system load transients.
*   **Minimum floor**: Boards may configure a minimum input current floor
    (default **0 mA**; new designs should leave this at 0 mA to comply with
    USB-PD standby power limits unless low-battery stability specifically
    requires it).

### Input Current Ramping

For uncertain or non-PD adapters (such as BC1.2 or proprietary chargers), boards
may enable software or hardware input current ramping so the charger gradually
increases current while monitoring for VBUS droop:

*   **Software ramping**: Delegates input current limit programming to the
    ramping controller, which steps current upward until VBUS stabilizes.
*   **Hardware ramping**: Supplies the charger IC with the supplier's maximum
    ramping current target and enables the charger's built-in hardware ramping
    loop.

### Dedicated Charger Limit Override

On systems with a dedicated charge port, the host may dynamically override the
dedicated charger's current and voltage limits while the dedicated port is the
active charge port (requests while another port is active are rejected). Because
this updates the live dedicated supplier entry, the host must re-apply the
override each time the dedicated adapter is replugged.

### AC-OK Reference Voltage Tracking

When the negotiated USB-PD voltage changes, charge manager updates the active
charger IC's AC-OK reference voltage threshold to match the negotiated PDO
voltage so external power presence detection remains accurate across different
voltage rails.

## USB-PD Renegotiation and USB Sourcing

### USB-PD Contract Renegotiation

Whenever the active charging state changes, charge manager coordinates USB-PD
contract updates:

*   **Active USB-C PD port**: Triggers a new USB-PD power request when the
    active port changes, when the uncapped current or voltage changes, or when
    the partner advertises a higher-power PDO than the current contract (unless
    DPS is actively managing sink voltage). Ceiling-only current reductions do
    not trigger renegotiation.
*   **Displaced USB-C PD port**: Triggers a new power request on the previously
    active USB-C port so it steps down to its standby sink contract (typically
    5 V) while no longer charging the system.

### USB-C Sourcing Delegation

Charge manager does not manage USB-C source current budgets. Allocating and
reporting how much current each USB-C port sources to attached peripherals is
delegated to the USB-C Device Policy Manager (see
[USB-A and USB-C Policies for Sourcing Power](./usb_power.md)).

## Host Reporting and Debouncing

### Power Change Notifications

Whenever the active charge port, active supplier, or effective input current
limit changes, charge manager notifies both internal EC power listeners and the
host OS so battery/charger status and UI indicators stay synchronized.

### Charger Type Debounce

On battery-equipped systems, newly attached chargers often progress through
multiple detection stages (for example, VBUS presence -> Type-C / BC1.2 ->
USB-PD). To avoid exposing transient intermediate states to the OS:

*   For **2 seconds** after a port's supplier information changes, power queries
    report the charger type as **unknown**.
*   Once the 2-second debounce window expires after a non-zero supplier
    attaches, charge manager emits a power-change notification so the OS
    re-reads the settled charger type.

On batteryless systems, this debounce is disabled because external power must
already be stable by the time the host boots and queries power status.

### Dynamic Power Selection (DPS) Power Masking

When DPS intentionally lowers the negotiated USB-PD voltage or current for
thermal or efficiency reasons, host power queries report the maximum power
selectable from the partner's advertised source capabilities rather than the
temporarily lowered contract. This prevents the OS from displaying misleading
low-power charger warnings.

### Port Status and VBUS Reporting Rules

Host power queries follow these reporting rules:

*   **Disconnected or unpopulated ports** (and queries for the active charging
    port when no port is charging) report disconnected with no charger type and
    zeroed voltage/current measurements.
*   **Sourcing ports** report **5 V** and the source current limit allocated by
    the USB-C policy manager.
*   **Connected sink ports that are not actively charging** report a nominal
    **5 V** rather than probing VBUS on an inactive port.
*   **Active charging ports** report live VBUS voltage read from the board's
    configured measurement source (charger IC, TCPC, PDC, or ADC).
*   **Ramping ports**: While input current ramping is active on the charging
    port, the reported current limit reflects the current ramped limit, while
    reported maximum current shows the maximum ramp target until ramping
    stabilizes (at which point both match the settled limit).
*   **PD charge logging**: When USB-PD event logging is enabled, power state
    snapshots are logged on port activation, port deactivation, active power
    limit changes, and inactive-port supplier updates.
