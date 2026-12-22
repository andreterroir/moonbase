.DEFAULT_GOAL := main

CC ?= cc
CFLAGS ?= -Wall -Wextra -Wconversion -std=gnu23 -march=native

OBJECTS := main.o rwal.o rwal_test.o unity/unity.o
DEPS := $(OBJECTS:.o=.d)

.PHONY: test clean blockdev loopdev loopdev-reset FORCE

main: main.o rwal.o
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(LDLIBS) -o $@

# Can this be a generic test rule?
rwal_test: rwal_test.o rwal.o unity/unity.o
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(LDLIBS) -o $@

system_test: system_test.o rwal.o unity/unity.o
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(LDLIBS) -o $@

$(OBJECTS): %.o: %.c .build-config
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP \
		-MF $(@:.o=.d) -MT $@ -c $< -o $@

shquote = '$(subst ','"'"',$(1))'

.build-config: FORCE
	@printf '%s\n' $(call shquote,$(CC)) $(call shquote,$(CPPFLAGS)) \
		$(call shquote,$(CFLAGS)) $(call shquote,$(LDFLAGS)) \
		$(call shquote,$(LDLIBS)) > $@.tmp
	@cmp -s $@.tmp $@ || mv $@.tmp $@
	@rm -f $@.tmp

MISSING_DEPS := $(filter-out $(wildcard $(DEPS)),$(DEPS))
ifneq ($(strip $(MISSING_DEPS)),)
$(MISSING_DEPS:.d=.o): FORCE
endif

FORCE:

-include $(DEPS)

test: rwal_test system_test
	./rwal_test
	./system_test

blockdev:
	@devs=$$(losetup --associated $@ --noheadings --output NAME) || exit 1; \
	for dev in $$devs; do \
		sudo losetup --detach "$$dev" || exit 1; \
	done
	dd if=/dev/zero of=$@ bs=1024 count=1024

loopdev: blockdev
	sudo losetup --find --show --nooverlap $<

loopdev-reset:
	@for dev in /dev/loop[0-9]*; do \
		if [ -f "$$dev" ]; then \
			sudo rm -- "$$dev" || exit 1; \
		fi; \
	done; \
	for sys in /sys/block/loop[0-9]*; do \
		[ -e "$$sys" ] || continue; \
		dev="/dev/$${sys##*/}"; \
		if [ ! -b "$$dev" ] && [ ! -e "$$sys/loop/backing_file" ]; then \
			sudo losetup --remove "$$dev" || exit 1; \
		fi; \
	done

clean:
	$(RM) main rwal rwal_test $(OBJECTS) $(DEPS) \
		.build-config .build-config.tmp
