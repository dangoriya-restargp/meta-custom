#
# Copyright (c) 2025, Digital Media Professionals. All rights reserved.
#

# Include dev_env.mk for local builds; when variables are passed externally
ifneq ($(wildcard ../build/dev_env.mk),)
include $(CURDIR)/../build/dev_env.mk
EXTRA_CFLAGS += -I./../libs/di1media/inc
else
EXTRA_CFLAGS += -I$(STAGING_DIR)/usr/include/di1media
endif

TARGET_DIR := .
APP_NAME := ppyoloe
TARGET_EXE := $(TARGET_DIR)/$(APP_NAME)

# Extra include paths
EXTRA_CFLAGS += -I$(STAGING_DIR)/usr/include/libdrm

# Project specific includes
EXTRA_CFLAGS += -I./../common
EXTRA_CFLAGS += -Wall -Werror
EXTRA_CFLAGS += -pthread

OBJ_DIR := obj
SRC_DIRS := $(CURDIR) \
			$(CURDIR)/../common

SRC_ROOT := $(abspath $(CURDIR)/..)
SOURCES  := $(foreach dir, $(SRC_DIRS), $(wildcard $(dir)/*.c) $(wildcard $(dir)/*.cpp))

# Convert source files to object files in OBJ_DIR
OBJS := $(patsubst $(SRC_ROOT)/%.cpp,$(OBJ_DIR)/%.o,\
		$(patsubst $(SRC_ROOT)/%.c,$(OBJ_DIR)/%.o,$(SOURCES)))
DEPS := $(OBJS:.o=.d)

CDEFS  := -DUSE_DI1 -DWITH_ML -DWITHOUT_OPENCV

LOCAL_CFLAGS := -std=c99 -Wall -c $(CDEFS) $(EXTRA_CFLAGS)
LOCAL_CXXFLAGS := -std=c++14 -Wall -c $(CDEFS) $(EXTRA_CFLAGS)
LOCAL_LDFLAGS :=

LIBS	:= -ldi1media -la3000 -la3000_inferencer -pthread

all : $(OBJ_DIR) $(TARGET_DIR) $(TARGET_EXE)

$(OBJ_DIR)/%.o: $(SRC_ROOT)/%.cpp Makefile
	@ mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(LOCAL_CXXFLAGS) -o $@ -c $<

$(OBJ_DIR)/%.o: $(SRC_ROOT)/%.c Makefile
	@ mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LOCAL_CFLAGS) -o $@ -c $<

$(TARGET_EXE): $(OBJS) Makefile
	$(CXX) $(LDFLAGS) $(LOCAL_LDFLAGS) -o $@ $(filter-out Makefile,$^) $(LIBS)
	$(STRIP) $@

$(TARGET_DIR):
	@ mkdir -p $@

$(OBJ_DIR):
	@ mkdir -p $@

rebuild:
	@ $(MAKE) clean
	@ $(MAKE) all

clean:
	@ rm -rf $(OBJ_DIR) $(TARGET_EXE)

ifeq ($(filter clean,$(MAKECMDGOALS)),)
-include $(DEPS)
endif

.PHONY: all clean rebuild
