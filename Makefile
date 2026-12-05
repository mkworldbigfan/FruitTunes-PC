TARGET  := FruitTunes
CC      := gcc
CFLAGS  := -std=c11 -O2 -Wall -Wextra -Iinclude -Ithird_party -Wno-unused-function -Wno-unused-parameter -Wno-format-truncation

SRCS    := source/main.c \
           source/font.c \
           source/covers.c \
           source/bpmshit.c \
           source/audiothingy.c \
           source/filezz.c \
           source/fnf2021lyricsvideo.c \
           source/lastfm.c \
           source/discord_rpc.c \
           source/qrcodegen.c \
           source/devicesyncThinggg.c \
           source/uiStuff.c

ifeq ($(OS),Windows_NT)
    TARGET  := build/$(TARGET).exe
    SRCS    += source/platform_win32.c source/smtc_win32.c
    LDFLAGS := -mwindows -lgdi32 -luser32 -lshell32 -lcomdlg32 -lole32 -lws2_32 -lwinhttp -lwinmm -lruntimeobject -lm
else
    TARGET  := build-linux/$(TARGET)
    SRCS    += source/platform_linux.c
    CFLAGS  += -D_GNU_SOURCE
    LDFLAGS := -lX11 -lXext -lpthread -ldl -lm
endif

OBJDIR := obj
OUTDIR := $(dir $(TARGET))
OBJS := $(SRCS:source/%.c=$(OBJDIR)/%.o)

.PHONY: all clean

all: $(TARGET)
	@mkdir -p "$(OUTDIR)assets"
	@cp -R assets/. "$(OUTDIR)assets/"

$(OBJDIR):
	@mkdir -p $(OBJDIR)

$(OBJDIR)/%.o: source/%.c include/app_state.h | $(OBJDIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(TARGET): $(OBJS) | $(OUTDIR)
	$(CC) $(OBJS) -o $@ $(LDFLAGS)
	@echo Built $(TARGET)

$(OUTDIR):
	@mkdir -p $@

clean:
	@rm -rf $(OBJDIR) $(TARGET)
