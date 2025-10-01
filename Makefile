CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra -std=c99 -D_XOPEN_SOURCE=700
PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin

PROGRAM = sn
SRC = sn.c
HDR = config.h

.PHONY: all clean install uninstall

all: $(PROGRAM)

$(PROGRAM): $(SRC) $(HDR)
	$(CC) $(CFLAGS) -o $(PROGRAM) $(SRC)

# Create config.h from config.def.h on first build if missing
config.h:
	@if [ ! -f config.h ]; then cp config.def.h config.h; fi

clean:
	rm -f $(PROGRAM)

install: $(PROGRAM)
	mkdir -p $(DESTDIR)$(BINDIR)
	cp -f $(PROGRAM) $(DESTDIR)$(BINDIR)/$(PROGRAM)
	chmod 755 $(DESTDIR)$(BINDIR)/$(PROGRAM)

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/$(PROGRAM)

