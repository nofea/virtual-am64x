# SPDX-License-Identifier: GPL-2.0-or-later
# Build rules for the virtual AM64x sources, entered through QEMU's hw/external hook.

# Public headers for boards (this repo's machine and downstream board repos).
vam64x_dep = declare_dependency(include_directories: include_directories('include'))

arm_common_ss.add(when: 'CONFIG_TI_AM64X', if_true: [vam64x_dep, files(
  'soc/ti-am64x.c',
  'soc/ti-k3-ctrl-mmr.c',
  'soc/ti-k3-gtc.c',
  'soc/ti-k3-mmcsd.c',
  'soc/ti-k3-sa2ul.c',
  'soc/ti-k3-sproxy.c',
  'soc/ti-k3-uart.c',
  'soc/ti-tifs.c',
  'soc/ti-tifs-proc.c',
  'soc/ti-tifs-security.c',
)])

arm_common_ss.add(when: 'CONFIG_AM64X_BARE', if_true: [vam64x_dep, files(
  'machine/am64x-bare.c',
  'machine/am64x-bare-fit.c',
)])
