#*******************************************************************************
# Open Access (OA) Make file
#
# Variable Definitions:
#
# CCPATH        = Compiler path.
# CXXOPTS       = Compiler flags.
# SHLIBTAIL     = Setting this to _sh causes the link to use the shared, 
#                 not static libs of the OpenAccess Software
# OPTMODE       = Set this to either dbg or opt, default is dbg
# LIB_64        = Specifies whether it is 64 Bit version.
#*******************************************************************************

# make sure we include only once

ifndef OA_INCLUDED
    OA_INCLUDED = 1

# Uncomment following line if application is to be compiled for 64 bit
# LIB_64 = 64bit

# OA_DIR points to the tools/ directory where you installed the
# OpenAccess include files and shared libs
    ifndef OA_DIR
        OA_DIR = $(CEROOT)/sw/oa/atf
    endif

    SYSNAME := $(OA_DIR)/bin/sysname
    PLATFORM = linux_rhel30_gcc411

    ifndef SYSNAME_OPTIONS
        #ifeq ($(OS_ARCH), x86_64)
            SYSNAME_OPTIONS	= _64
        #else
        #    SYSNAME_OPTIONS	= _32
        #endif
    endif

    ifeq ($(LIB_64),64bit)
        SYSNAME_OPTIONS = _64
    endif

    LIB_SO_EXT = .so

    ifeq ($(OS_TYPE),Linux)
        COMPILER_PATH = /home/utils/gcc-5.3.0
        CCPATH   = $(COMPILER_PATH)/bin/g++
        CXXOPTS  = -Wno-ctor-dtor-privacy
        CXXOPTS_SO = $(CXXOPTS)
        SYS_LD_SO = -shared
        CXXPIC = -fPIC
        SYSLIBS  = -ldl

        # For gcc411 support
        ifeq ($(PLATFORM),linux_rhel30_gcc411)
            CCPATH   = $(COMPILER_PATH)/bin/g++  
            ifeq ($(SYSNAME_OPTIONS),_32)
                CXXOPTS += -m32
                CXXOPTS_SO += -m32
            endif
        endif
    endif

    # Default to dbg mode
    ifndef OPTMODE
        OPTMODE = dbg
    endif

    ifeq ($(OPTMODE),dbg) 
        LIB_OPT=dbg
        DEBUG = -g
    else
        LIB_OPT=opt
        DEBUG = -O
    endif

    OA_LIB_DIR = $(OA_DIR)/lib/$(PLATFORM)$(SYSNAME_OPTIONS)/$(LIB_OPT)

    OA_LIB_LIST = $(OA_LIB_DIR)/liboaCommon$(LIB_SO_EXT) \
                $(OA_LIB_DIR)/liboaBase$(LIB_SO_EXT) \
                $(OA_LIB_DIR)/liboaPlugIn$(LIB_SO_EXT) \
                $(OA_LIB_DIR)/liboaDM$(LIB_SO_EXT) \
                $(OA_LIB_DIR)/liboaTech$(LIB_SO_EXT) \
                $(OA_LIB_DIR)/liboaDesign$(LIB_SO_EXT)
    OA_LDLIBS = -loaCommon -loaBase -loaPlugIn -loaDM -loaTech -loaDesign

endif
