include ../../Makefile.include LIBFFI-VERSION ../../download-files.include
DEPS = ../../Makefile.include Makefile LIBFFI-VERSION ../../download-files.include

# libffi's src/arm/sysv.S deliberately encodes VFP instructions through
# FPA-style STC/LDC opcodes ("so that we do not need .fpu vfp") and uses
# relaxed IT-block syntax. clang's integrated assembler accepts that on an
# armv7-a target but rejects both on -march=armv8-a (tuned 32-bit Android
# builds), so drop arch overrides for this target only; its call trampolines
# gain nothing measurable from armv8 codegen. Flags arrive via several
# channels (CFLAGS, CPPFLAGS, configure-recorded AM_CFLAGS), so strip them all.
CFLAGS := $(filter-out -march=%,$(CFLAGS))
CPPFLAGS := $(filter-out -march=%,$(CPPFLAGS))
CXXFLAGS := $(filter-out -march=%,$(CXXFLAGS))
LDFLAGS := $(filter-out -march=%,$(LDFLAGS))
export CFLAGS CPPFLAGS CXXFLAGS LDFLAGS

# configuration settings
CONFIGURE= ./configure --prefix=$(PREFIX) \
                       --libdir=$(PREFIX)/lib \
                       --disable-multi-os-directory \
                       --disable-shared \
                       --disable-builddir

LIBDYLIB=$(PLATFORM)/.libs/$(LIBNAME).a

all: .installed-$(PLATFORM)

.configured-$(PLATFORM): $(DEPS) | $(TARBALLS_LOCATION)/$(ARCHIVE).$(HASH_TYPE)
	rm -rf $(PLATFORM); mkdir -p $(PLATFORM)
	cd $(PLATFORM); $(ARCHIVE_TOOL) $(ARCHIVE_TOOL_FLAGS) $(TARBALLS_LOCATION)/$(ARCHIVE)
	cd $(PLATFORM); $(CONFIGURE)
# libffi's src/arm/sysv.S uses FPA-encoded VFP opcodes that clang rejects under
# -march=armv8-a (tuned 32-bit android) but accepts on armv7-a. The tuned march
# leaks into this target's generated Makefiles via AM_CFLAGS, so strip it out
# from every generated Makefile here; trampolines don't benefit from armv8 codegen.
	@for mf in $$(find $(PLATFORM) -name Makefile 2>/dev/null); do sed -i 's/-march=armv8-a[^ ]*//g' "$$mf"; done
	touch $@

$(LIBDYLIB): .configured-$(PLATFORM)
	$(MAKE) -j 1 -C $(PLATFORM)
	touch $@

.installed-$(PLATFORM): $(LIBDYLIB)
	$(MAKE) -C $(PLATFORM) install
	touch $@

clean:
	$(MAKE) -C $(PLATFORM) clean
	rm -f .installed-$(PLATFORM) .configured-$(PLATFORM)

distclean::
	rm -rf $(PLATFORM) .installed-$(PLATFORM) .configured-$(PLATFORM)
