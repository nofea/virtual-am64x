# SPDX-License-Identifier: MIT
#
# Verbs:
#   make container  build the build/test container image
#   make fetch-qemu check out the QEMU commit pinned in sources.lock (output: qemu/)
#   make build      build QEMU with the AM64x models     (output: build/qemu)
#   make guest      build the test guest: kernel, initramfs, U-Boot, SD image (output: build/guest)
#   make test       run the qtest and boot tests
#   make check      build + guest + test
#   make shell      open a shell in the container
#   make clean      remove build outputs
#
# Every verb except container/shell/clean runs inside the container, unless
# IN_CONTAINER=1 is set (as it is inside the container).

IMAGE      := vam64x-dev
QEMU_SRC   := qemu
BUILD      := build
QEMU_BUILD := $(BUILD)/qemu
GUEST      := $(BUILD)/guest
GLUE       := $(wildcard glue/*.patch)
QEMU_BIN   := $(QEMU_BUILD)/qemu-system-aarch64

PODMAN_TTY := $(shell [ -t 0 ] && echo -t)
PODMAN_RUN := podman run --rm -i $(PODMAN_TTY) --userns=keep-id -e IN_CONTAINER=1 \
              -v $(CURDIR):/work:Z -w /work $(IMAGE)

.PHONY: container fetch-qemu build guest test check shell clean glue

ifeq ($(IN_CONTAINER),1)

fetch-qemu:
	scripts/fetch-git.sh sources.lock QEMU $(QEMU_SRC)

glue: fetch-qemu
	@for patch in $(GLUE); do \
		if git -C $(QEMU_SRC) apply --reverse --check ../$$patch 2>/dev/null; then \
			echo "glue: $$patch already applied"; \
		else \
			git -C $(QEMU_SRC) apply ../$$patch; \
		fi; \
	done
	python3 scripts/qemu-link-external.py $(QEMU_SRC) vam64x=src

$(QEMU_BUILD)/build.ninja: | glue
	mkdir -p $(QEMU_BUILD)
	cd $(QEMU_BUILD) && ../../$(QEMU_SRC)/configure --target-list=aarch64-softmmu \
		--enable-slirp --enable-fdt=system --disable-docs --disable-werror

build: glue $(QEMU_BUILD)/build.ninja
	ninja -C $(QEMU_BUILD) qemu-system-aarch64

guest:
	scripts/build-guest.sh $(GUEST)

test:
	VAM64X_QEMU=$(QEMU_BIN) VAM64X_GUEST=$(GUEST) python3 -m pytest -v tests

check: build guest test

else

fetch-qemu build guest test check:
	$(PODMAN_RUN) make $@

endif

container:
	podman build -t $(IMAGE) container

shell:
	$(PODMAN_RUN) bash

clean:
	rm -rf $(BUILD)
	rm -rf $(QEMU_SRC)/hw/external
	if [ -d $(QEMU_SRC)/.git ]; then git -C $(QEMU_SRC) checkout -- .; fi
