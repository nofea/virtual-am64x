# Security policy

virtual-am64x runs guest software (BSP images) that should be treated as
untrusted. Its device models parse data the guest controls, such as TI-SCI
messages and, later, boot images.

## Reporting a vulnerability

Please report vulnerabilities privately through GitHub's "Report a
vulnerability" (private security advisory) on this repository. Do not open a
public issue. Expect an acknowledgement within 7 days.

## Supported versions

Only the latest release receives fixes.

## Safe use

- Run QEMU as an unprivileged user (the provided container does).
- Keep QMP, the monitor and the gdbstub on unix sockets or 127.0.0.1.
- Use user-mode networking unless you need a tap device.
