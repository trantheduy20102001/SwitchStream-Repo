#---------------------------------------------------------------------------------
# SwitchStream - Makefile (devkitPro / libnx / SDL2)
#
# Yêu cầu cài sẵn các gói (dkp-pacman -S ...):
#   switch-dev switch-sdl2 switch-sdl2_image switch-sdl2_ttf
#   switch-curl switch-mbedtls switch-jansson switch-zlib switch-bzip2 switch-libmpv
#   switch-libjpeg-turbo switch-libpng switch-freetype switch-libwebp
#
# (Dùng switch-jansson thay vì cJSON — devkitPro không có gói switch-cjson
# chính thức, "switch-cjson" trong bản README trước là SAI, gây lỗi
# "cjson/cJSON.h: No such file or directory" khi build.)
#---------------------------------------------------------------------------------
.SUFFIXES:

ifeq ($(strip $(DEVKITPRO)),)
$(error "Please set DEVKITPRO in your environment. export DEVKITPRO=<path to>/devkitpro")
endif

TOPDIR ?= $(CURDIR)
include $(DEVKITPRO)/libnx/switch_rules

#---------------------------------------------------------------------------------
# TARGET is the name of the output
# BUILD is the directory where object files & intermediate files will be placed
# SOURCES is a list of directories containing source code
# DATA is a list of directories containing data files
# INCLUDES is a list of directories containing header files
# ROMFS is the directory containing data to be added to RomFS
#---------------------------------------------------------------------------------
TARGET      :=  SwitchStream
BUILD       :=  build
SOURCES     :=  source
DATA        :=  data
INCLUDES    :=  source
ROMFS       :=  romfs

APP_TITLE       := SwitchStream
APP_AUTHOR      := You
APP_VERSION     := 1.7.3
# ⚠️ Giữ đúng số này khớp với APP_VERSION trong source/version.h mỗi khi
# bạn phát hành bản mới lên GitHub Releases (tính năng tự cập nhật so
# sánh với source/version.h, không đọc dòng này).
APP_TITLEID     := 0100000000535354
# Đổi ICON path nếu bạn có icon riêng (jpg 256x256)
# Dùng biến ICON (không phải APP_ICON) để Makefile tự ghép đường dẫn đầy
# đủ $(TOPDIR)/assets/icon.jpg — đường dẫn tương đối sẽ lỗi
# "Failed to open input icon!" vì bước tạo .nro chạy trong thư mục build/.
ICON            := assets/icon.jpg

#---------------------------------------------------------------------------------
# options for code generation
#---------------------------------------------------------------------------------
ARCH    :=  -march=armv8-a -mtune=cortex-a57 -mtp=soft -fPIC -ftls-model=local-exec

CFLAGS  :=  -g -Wall -O2 -ffunction-sections \
            $(ARCH) $(BUILD_CFLAGS) \
            -D__SWITCH__

CFLAGS  +=  $(INCLUDE) -D__SWITCH__

CXXFLAGS := $(CFLAGS) -fno-rtti -fno-exceptions -std=gnu++17

ASFLAGS :=  -g $(ARCH)
LDFLAGS :=  -specs=$(DEVKITPRO)/libnx/switch.specs -g $(ARCH) -Wl,-Map,$(notdir $*.map)

# Dùng pkg-config của devkitPro để tự lấy ĐỦ thư viện phụ thuộc theo đúng
# thứ tự (freetype cần harfbuzz, SDL2 cần EGL/mesa, curl cần mbedtls...).
# Ghi tay danh sách -l... dễ thiếu, gây lỗi "undefined reference to hb_...".
PKGCONF  := $(DEVKITPRO)/portlibs/switch/bin/aarch64-none-elf-pkg-config

# Hỏi pkg-config TỪNG thư viện riêng (--static để lấy đủ thư viện phụ thuộc),
# để 1 thư viện lỗi không làm mất cả danh sách.
MPV_LIBS   := $(shell $(PKGCONF) --static --libs mpv 2>/dev/null)
OTHER_LIBS := $(shell $(PKGCONF) --static --libs SDL2_ttf SDL2_image libcurl jansson 2>/dev/null)

ifeq ($(strip $(MPV_LIBS)),)
$(info ========================================================================)
$(info [SwitchStream] pkg-config KHONG tim thay libmpv. Loi cua pkg-config:)
$(info $(shell $(PKGCONF) --static --libs mpv 2>&1))
$(info Hay chay: pacman -S --needed switch-libmpv)
$(info ========================================================================)
MPV_LIBS := -lmpv
endif

# Dự phòng nếu máy không có pkg-config (gói switch-pkg-config)
ifeq ($(strip $(OTHER_LIBS)),)
OTHER_LIBS := -Wl,--start-group \
            -lSDL2_ttf -lSDL2_image -lSDL2 \
            -lharfbuzz -lfreetype -lpng -ljpeg -lwebpdemux -lwebp \
            -lcurl -lmbedtls -lmbedx509 -lmbedcrypto -ljansson \
            -lbz2 -lz -lEGL -lglapi -ldrm_nouveau \
            -Wl,--end-group
endif

# mpv đứng trước để các thư viện nó cần (SDL2, ffmpeg...) được link sau nó
LIBS    :=  $(MPV_LIBS) $(OTHER_LIBS) -lstdc++ -lnx -lm

#---------------------------------------------------------------------------------
# list of directories containing libraries, this must be the top level
# containing include and lib
#---------------------------------------------------------------------------------
LIBDIRS := $(PORTLIBS) $(LIBNX)

#---------------------------------------------------------------------------------
# no real need to edit anything past this point unless you need to add additional
# rules for different file extensions
#---------------------------------------------------------------------------------
ifneq ($(BUILD),$(notdir $(CURDIR)))
#---------------------------------------------------------------------------------

export OUTPUT   :=  $(CURDIR)/$(TARGET)
export TOPDIR   :=  $(CURDIR)

export VPATH    :=  $(foreach dir,$(SOURCES),$(CURDIR)/$(dir)) \
                    $(foreach dir,$(DATA),$(CURDIR)/$(dir))

export DEPSDIR  :=  $(CURDIR)/$(BUILD)

CFILES      :=  $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c)))
CPPFILES    :=  $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.cpp)))
SFILES      :=  $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.s)))
BINFILES    :=  $(foreach dir,$(DATA),$(notdir $(wildcard $(dir)/*.*)))

#---------------------------------------------------------------------------------
# use CXX for linking if any C++ files
#---------------------------------------------------------------------------------
ifeq ($(strip $(CPPFILES)),)
export LD   :=  $(CC)
else
export LD   :=  $(CXX)
endif

export OFILES_BIN   :=  $(addsuffix .o,$(BINFILES))
export OFILES_SRC    :=  $(CPPFILES:.cpp=.o) $(CFILES:.c=.o) $(SFILES:.s=.o)
export OFILES   :=  $(OFILES_BIN) $(OFILES_SRC)
export HFILES_BIN   :=  $(addsuffix .h,$(subst .,_,$(BINFILES)))

export INCLUDE  :=  $(foreach dir,$(INCLUDES),-I$(CURDIR)/$(dir)) \
                    $(foreach dir,$(LIBDIRS),-I$(dir)/include) \
                    -I$(CURDIR)/$(BUILD)

export LIBPATHS :=  $(foreach dir,$(LIBDIRS),-L$(dir)/lib)

ifeq ($(strip $(ICON)),)
    icons := $(wildcard *.jpg)
    ifneq (,$(findstring $(TARGET).jpg,$(icons)))
        export APP_ICON := $(TOPDIR)/$(TARGET).jpg
    else
        ifneq (,$(findstring icon.jpg,$(icons)))
            export APP_ICON := $(TOPDIR)/icon.jpg
        endif
    endif
else
    export APP_ICON := $(TOPDIR)/$(ICON)
endif

ifeq ($(strip $(NO_ICON)),)
    export NROFLAGS += --icon=$(APP_ICON)
endif

ifeq ($(strip $(NO_NACP)),)
    export NROFLAGS += --nacp=$(CURDIR)/$(TARGET).nacp
endif

ifneq ($(APP_TITLEID),)
    export NACPFLAGS += --titleid=$(APP_TITLEID)
endif

ifneq ($(ROMFS),)
    export NROFLAGS += --romfsdir=$(CURDIR)/$(ROMFS)
endif

.PHONY: $(BUILD) clean all

#---------------------------------------------------------------------------------
all: $(BUILD)

$(BUILD):
	@[ -d $@ ] || mkdir -p $@
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

clean:
	@echo clean ...
	@rm -fr $(BUILD) $(TARGET).pfs0 $(TARGET).nso $(TARGET).nro $(TARGET).nacp $(TARGET).elf

#---------------------------------------------------------------------------------
else
.PHONY: all

DEPENDS :=  $(OFILES:.o=.d)

all : $(OUTPUT).nro

$(OUTPUT).nro : $(OUTPUT).elf $(OUTPUT).nacp

$(OUTPUT).elf : $(OFILES)

$(OFILES_SRC) : $(HFILES_BIN)

-include $(DEPENDS)

endif
