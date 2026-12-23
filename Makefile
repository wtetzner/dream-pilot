CARGO ?= cargo
HOST_CC ?= cc
BUILD := build
CARGO_TARGET := $(BUILD)/cargo

ifeq ($(OS),Windows_NT)
CLIENT := dream-pilot.exe
else
CLIENT := dream-pilot
endif

.PHONY: all disc receiver toolchain client push check check-receiver-ui check-gdrom-command check-vmu-target check-receiver-clock check-receiver-settings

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
	"$(HOST_CC)" -std=c11 -Wall -Wextra -Werror -I. receiver_ui.c receiver_timezones.c tests/receiver_ui.c -o "$(BUILD)/receiver-ui-test"
	"$(BUILD)/receiver-ui-test"

check-gdrom-command:
	mkdir -p "$(BUILD)"
	"$(HOST_CC)" -std=c11 -Wall -Wextra -Werror -I. -Itests/gdrom-stubs gdrom_command.c tests/gdrom_command.c -o "$(BUILD)/gdrom-command-test"
	"$(BUILD)/gdrom-command-test"

check-vmu-target:
	mkdir -p "$(BUILD)"
	"$(HOST_CC)" -std=c11 -Wall -Wextra -Werror -I. -Itests/vmu-target-stubs vmu_target.c tests/vmu_target.c -o "$(BUILD)/vmu-target-test"
	"$(BUILD)/vmu-target-test"

check-receiver-clock:
	mkdir -p "$(BUILD)"
	"$(HOST_CC)" -std=c11 -Wall -Wextra -Werror -I. receiver_ntp.c tests/receiver_ntp.c -o "$(BUILD)/receiver-ntp-test"
	"$(BUILD)/receiver-ntp-test"
	"$(HOST_CC)" -std=c11 -Wall -Wextra -Werror -I. receiver_timezones.c tests/receiver_timezones.c -o "$(BUILD)/receiver-timezones-test"
	"$(BUILD)/receiver-timezones-test"
	"$(HOST_CC)" -std=gnu11 -Wall -Wextra -Werror -I. -Itests/receiver-clock-stubs \
	    -Dsocket=clock_test_socket -Dsendto=clock_test_sendto -Drecvfrom=clock_test_recvfrom \
	    -Dclose=clock_test_close -Dtime=clock_test_time receiver_clock.c receiver_ntp.c receiver_timezones.c tests/receiver_clock.c -o "$(BUILD)/receiver-clock-test"
	"$(BUILD)/receiver-clock-test"

check-receiver-settings:
	mkdir -p "$(BUILD)"
	"$(HOST_CC)" -std=c11 -Wall -Wextra -Werror -I. -Itests/receiver-settings-stubs receiver_settings.c receiver_timezones.c tests/receiver_settings.c -o "$(BUILD)/receiver-settings-test"
	"$(BUILD)/receiver-settings-test"
