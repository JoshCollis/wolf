.PHONY: all install test

# These are the paths used by the system units and the dispatcher.
libexecdir = /usr/local/libexec/wolf-host-launcher
systemdunitdir = /usr/local/lib/systemd/system
docdir = /usr/local/share/doc/wolf-host-launcher

# Set CONTROLLER=0 for desktop/audio launch without the native x86-64 relay.
CONTROLLER ?= 1
ifeq ($(CONTROLLER),1)
controller = relay
endif

all: $(controller)

relay: relay.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -std=c11 -Wall -Wextra $(LDFLAGS) -o $@ $< $(LDLIBS)

install: all
	install -d "$(DESTDIR)$(libexecdir)" "$(DESTDIR)$(systemdunitdir)" "$(DESTDIR)$(docdir)"
	install -m 0755 dispatch.py session.py $(controller) "$(DESTDIR)$(libexecdir)"
	install -m 0644 config.py desktop.py controllers.py "$(DESTDIR)$(libexecdir)"
	install -m 0644 systemd/*.service systemd/*.path "$(DESTDIR)$(systemdunitdir)"
	install -m 0644 README.md profiles.example.json "$(DESTDIR)$(docdir)"

test: all
	PYTHONDONTWRITEBYTECODE=1 python3 -m unittest discover -s tests -v
