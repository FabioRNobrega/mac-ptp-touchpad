APP        := ptp-touchpad
LABEL      := io.github.fabiornobrega.ptp-touchpad
PREFIX     ?= $(HOME)/.local
BINDIR     := $(PREFIX)/bin
AGENT      := $(HOME)/Library/LaunchAgents/$(LABEL).plist
LOG        := $(HOME)/Library/Logs/$(APP).log
UID        := $(shell id -u)
DOMAIN     := gui/$(UID)
# Extra driver options, e.g.  make install ARGS="--speed 1.3 --no-tap"
ARGS       ?=

CFLAGS     ?= -O2 -Wall -Wextra
FRAMEWORKS := -framework IOKit -framework CoreFoundation -framework ApplicationServices

.PHONY: all install uninstall permissions start stop restart status logs run check probe clean help

all: $(APP)

$(APP): ptp-touchpad.c
	clang $(CFLAGS) -o $@ $< $(FRAMEWORKS)

help:
	@echo "make            build the driver"
	@echo "make check      check that your keyboard is found and its touchpad is in touchpad mode"
	@echo "make probe      print raw touch reports (Ctrl+C to stop)"
	@echo "make run        run the driver in this terminal (Ctrl+C to stop)"
	@echo "make install    install and start it at every login (ARGS=\"...\" for options)"
	@echo "make permissions  open the macOS privacy settings the driver needs"
	@echo "make status | logs | restart | stop | start"
	@echo "make uninstall  stop it and remove everything make install added"

check: $(APP)
	./$(APP) --check $(ARGS)

probe: $(APP)
	./$(APP) --probe $(ARGS)

run: $(APP)
	./$(APP) $(ARGS)

install: $(APP)
	install -d "$(BINDIR)" "$(HOME)/Library/LaunchAgents" "$(HOME)/Library/Logs"
	install -m 755 $(APP) "$(BINDIR)/$(APP)"
	./launchd/make-plist.sh "$(LABEL)" "$(BINDIR)/$(APP)" "$(LOG)" $(ARGS) > "$(AGENT)"
	-launchctl bootout $(DOMAIN)/$(LABEL) 2>/dev/null
	launchctl bootstrap $(DOMAIN) "$(AGENT)"
	@echo
	@echo "Installed $(BINDIR)/$(APP); it now starts at every login."
	@echo "Next: run 'make permissions' and allow $(APP) in Input Monitoring and Accessibility."

permissions:
	@echo "Add $(BINDIR)/$(APP) to BOTH lists (click +, press Cmd+Shift+G and paste the path),"
	@echo "or drag it in from the Finder window that opens. Then run 'make restart'."
	open "x-apple.systempreferences:com.apple.preference.security?Privacy_ListenEvent"
	open "x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility"
	open -R "$(BINDIR)/$(APP)"

start:
	launchctl bootstrap $(DOMAIN) "$(AGENT)"

stop:
	-launchctl bootout $(DOMAIN)/$(LABEL)

restart:
	launchctl kickstart -k $(DOMAIN)/$(LABEL)

status:
	@launchctl print $(DOMAIN)/$(LABEL) 2>/dev/null | grep -E '^\s*(state|pid|last exit code) =' \
		|| echo "Not running (not installed, or stopped)."
	@echo "--- last log lines ($(LOG)) ---"
	@tail -n 8 "$(LOG)" 2>/dev/null || true

logs:
	tail -f "$(LOG)"

uninstall:
	-launchctl bootout $(DOMAIN)/$(LABEL) 2>/dev/null
	rm -f "$(AGENT)" "$(BINDIR)/$(APP)"
	@echo "Removed. You can also remove $(APP) from Input Monitoring and Accessibility."

clean:
	rm -f $(APP)
