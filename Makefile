CARGO ?= cargo
HOST_CC ?= cc
BUILD := build
CARGO_TARGET := $(BUILD)/cargo
DREAMCAST_SRC := dreamcast/src
DREAMCAST_TESTS := dreamcast/tests

ifeq ($(OS),Windows_NT)
CLIENT := dream-pilot.exe
else
CLIENT := dream-pilot
endif

.PHONY: all disc receiver toolchain client push check check-receiver-ui check-gdrom-command check-vmu-target check-receiver-clock check-receiver-settings check-disc-boot

all: disc client

disc: receiver
	+@bash ./disc.sh "$(MAKE)"

receiver: toolchain
	+@bash ./build.sh "$(MAKE)" all

toolchain:
	+@bash ./build.sh "$(MAKE)" toolchain

client:
	"$(CARGO)" build --manifest-path client/Cargo.toml --target-dir "$(CARGO_TARGET)" --locked --release
	cp "$(CARGO_TARGET)/release/$(CLIENT)" "$(BUILD)/$(CLIENT).new"
	mv -f "$(BUILD)/$(CLIENT).new" "$(CLIENT)"
ifeq ($(shell uname -s),Darwin)
	@bash tools/macos_bundle.sh "$(BUILD)/DreamPilot.app" "$(CLIENT)" "$(BUILD)/gdemu/disc.cdi"
endif

export HOST SLOT VMS NAME PORT REPLACE DATA GDEMU_CATALOG

push: client
	@set -- push; \
	case "$$REPLACE" in \
		0) set -- "$$@" --no-replace ;; \
		''|1) ;; \
		*) echo 'Set REPLACE to 0 or 1.' >&2; exit 2 ;; \
	esac; \
	case "$$DATA" in \
		1) set -- "$$@" --data ;; \
		''|0) ;; \
		*) echo 'Set DATA=1 to upload a VMU data file.' >&2; exit 2 ;; \
	esac; \
	if [ -n "$$PORT" ]; then set -- "$$@" --port "$$PORT"; fi; \
	if [ -n "$$HOST" ]; then set -- "$$@" --host "$$HOST"; fi; \
	if [ -z "$$VMS" ]; then \
		echo 'Usage: make push VMS=file.vms [SLOT=A1] [HOST=192.168.1.42] [DATA=1] [REPLACE=0]' >&2; \
		exit 2; \
	fi; \
	if [ -n "$$NAME" ]; then set -- "$$@" --name "$$NAME"; fi; \
	exec "./$(CLIENT)" "$$@" -- "$$VMS$${SLOT:+:$$SLOT}"

check:
	"$(CARGO)" test --manifest-path client/Cargo.toml --target-dir "$(CARGO_TARGET)" --locked

check-receiver-ui:
	mkdir -p "$(BUILD)"
	"$(HOST_CC)" -std=c11 -Wall -Wextra -Werror -I$(DREAMCAST_SRC) $(DREAMCAST_SRC)/receiver_ui.c $(DREAMCAST_SRC)/receiver_timezones.c $(DREAMCAST_TESTS)/receiver_ui.c -o "$(BUILD)/receiver-ui-test"
	"$(BUILD)/receiver-ui-test"

check-gdrom-command:
	mkdir -p "$(BUILD)"
	"$(HOST_CC)" -std=c11 -Wall -Wextra -Werror -I$(DREAMCAST_SRC) -I$(DREAMCAST_TESTS)/gdrom-stubs $(DREAMCAST_SRC)/gdrom_command.c $(DREAMCAST_TESTS)/gdrom_command.c -o "$(BUILD)/gdrom-command-test"
	"$(BUILD)/gdrom-command-test"

check-vmu-target:
	mkdir -p "$(BUILD)"
	"$(HOST_CC)" -std=c11 -Wall -Wextra -Werror -I$(DREAMCAST_SRC) -I$(DREAMCAST_TESTS)/vmu-target-stubs $(DREAMCAST_SRC)/vmu_target.c $(DREAMCAST_TESTS)/vmu_target.c -o "$(BUILD)/vmu-target-test"
	"$(BUILD)/vmu-target-test"

check-receiver-clock:
	mkdir -p "$(BUILD)"
	"$(HOST_CC)" -std=c11 -Wall -Wextra -Werror -I$(DREAMCAST_SRC) $(DREAMCAST_SRC)/receiver_ntp.c $(DREAMCAST_TESTS)/receiver_ntp.c -o "$(BUILD)/receiver-ntp-test"
	"$(BUILD)/receiver-ntp-test"
	"$(HOST_CC)" -std=c11 -Wall -Wextra -Werror -I$(DREAMCAST_SRC) $(DREAMCAST_SRC)/receiver_timezones.c $(DREAMCAST_TESTS)/receiver_timezones.c -o "$(BUILD)/receiver-timezones-test"
	"$(BUILD)/receiver-timezones-test"
	"$(HOST_CC)" -std=gnu11 -Wall -Wextra -Werror -I$(DREAMCAST_SRC) -I$(DREAMCAST_TESTS)/receiver-clock-stubs \
	    -Dsocket=clock_test_socket -Dsendto=clock_test_sendto -Drecvfrom=clock_test_recvfrom \
	    -Dclose=clock_test_close -Dtime=clock_test_time $(DREAMCAST_SRC)/receiver_clock.c $(DREAMCAST_SRC)/receiver_ntp.c $(DREAMCAST_SRC)/receiver_timezones.c $(DREAMCAST_TESTS)/receiver_clock.c -o "$(BUILD)/receiver-clock-test"
	"$(BUILD)/receiver-clock-test"

check-receiver-settings:
	mkdir -p "$(BUILD)"
	"$(HOST_CC)" -std=c11 -Wall -Wextra -Werror -I$(DREAMCAST_SRC) -I$(DREAMCAST_TESTS)/receiver-settings-stubs $(DREAMCAST_SRC)/receiver_settings.c $(DREAMCAST_SRC)/receiver_timezones.c $(DREAMCAST_TESTS)/receiver_settings.c -o "$(BUILD)/receiver-settings-test"
	"$(BUILD)/receiver-settings-test"

check-disc-boot:
	mkdir -p "$(BUILD)"
	"$(HOST_CC)" -std=c11 -Wall -Wextra -Werror -DDISC_BOOT_HOST_TEST -I$(DREAMCAST_SRC) -I$(DREAMCAST_TESTS)/disc-boot-stubs $(DREAMCAST_SRC)/disc_boot.c $(DREAMCAST_TESTS)/disc_boot.c -o "$(BUILD)/disc-boot-test"
	"$(BUILD)/disc-boot-test"
