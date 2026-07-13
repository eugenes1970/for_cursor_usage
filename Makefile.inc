#*******************************************************************************
#
#  Common make include settings
#
#                Copyright 2020 Mellanox Technologies
#                         All Rights Reserved.
#
#  $Author: odedh $
#  $Revision: #1 $
#  $Date: 2021/01/28 $
#  
#*******************************************************************************

include Makefile_oa.inc

#             
#  Global variables definition
#                                                                             

SHELL = /bin/sh
MKDIR = mkdir -p
UTILS = /home/utils
CP = /bin/cp

OS_TYPE	:= $(shell uname -s)
OS_ARCH	:= $(shell uname -m)

SYNC_ROOT := $(CEROOT)/sw/cpplibs/Synchronicity/release/

# Compiler version, and correspondent standard library
CC_ROOT = $(UTILS)/gcc
CC_VER  = 5.3.0
CC_HOME = $(CC_ROOT)-$(CC_VER)
CC = $(CC_ROOT)-$(CC_VER)/bin/g++
CFLAGS = -std=c++11 -ggdb $(OPT) -fno-strict-aliasing -Wall -Wno-unused-variable -fPIC -UBOOST_LOG_DYN_LINE -UBOOST_ALL_DYN_LINK 
COMP = -pg -g -pipe -Wno-ctor-dtor-privacy -Wno-write-strings -D_FORTIFY_SOURCE=2 -fexceptions -fstack-protector --param=ssp-buffer-size=4 -m64 -D_GNU_SOURCE -D_FILE_OFFSET_BITS=64 -D_LARGEFILE_SOURCE -fno-strict-aliasing -fwrapv -rdynamic 

#  
#  Boost Library settings 
#

BOOST_VER     = 1.64.0
BOOST_CCVER   = 5.3.0
BOOST_HOME    = $(UTILS)/boost-$(BOOST_VER)/gcc-$(BOOST_CCVER)
BOOST_LIBS_SHORT = libboost_regex.a libboost_program_options.a libboost_system.a libboost_filesystem.a libboost_iostreams.a 
BOOST_LIB_LONG += $(foreach lib,$(LIB_BOOST_LIBS_SHORT),$(BOOST_HOME/lib)/$(lib))
BOOST_LDFLAGS = -Wl,--whole-archive $(LIB_BOOST_LIB_LONG) -Wl,--no-whole-archive

INCLUDE:= \
	-I $(CC_HOME)/include \
	-isystem $(OA_DIR)/cpp/common \
	-isystem $(OA_DIR)/include/oa \
	-I $(BOOST_HOME)/include 

LDFLAGS= -rdynamic \
	-L$(CC_HOME)/lib64 -Wl,--rpath,$(CC_HOME)/lib64 \
 	-L$(OA_LIB_DIR) -Wl,-rpath,$(OA_LIB_DIR) \
	-L$(BOOST_HOME)/lib -Wl,-rpath,$(BOOST_HOME)/lib 

LDLIBS= -lpthread -lrt -ldl -lstdc++ $(OA_LDLIBS)

#     
#  Color functionality
#

RESET          = \033[0m
DIMM           = \e[2mDim
make_std_color = \033[1;3$1m      # defined for 1 through 7
make_color     = \033[38;5;$1m  # defined for 1 through 255
WRN_COLOR = $(strip $(call make_std_color,3))
ERR_COLOR = $(strip $(call make_std_color,1))
TS1_COLOR = $(strip $(call make_std_color,1))
TS2_COLOR = $(strip $(call make_std_color,2))
TS3_COLOR = $(strip $(call make_std_color,3))
TS4_COLOR = $(strip $(call make_std_color,4))
TS5_COLOR = $(strip $(call make_std_color,5))
TS6_COLOR = $(strip $(call make_std_color,6))
TS7_COLOR = $(strip $(call make_std_color,7))
STD_COLOR = $(strip $(call make_color,8))
COLOR_OUTPUT = 2>&1 |                                   \
    while IFS='' read -r line; do                       \
        if  [[ $$line == *:[\ ]error:* ]]; then         \
            echo -e "$(ERR_COLOR)$${line}$(RESET)";     \
        elif [[ $$line == *:[\ ]warning:* ]]; then      \
            echo -e "$(WRN_COLOR)$${line}$(RESET)";     \
        else                                            \
            echo -e "$(STD_COLOR)$${line}$(RESET)";     \
        fi;                                             \
    done; exit $${PIPESTATUS[0]};

