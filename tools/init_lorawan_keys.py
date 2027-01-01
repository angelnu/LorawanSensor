#!/usr/bin/env python3

# This tool allows to program unique lorawan keys in the last flash memory page which is then used
# in arduino as pseudo EEPROM
# It also supports setting option bytes
#
# Programmer backends (first match wins with --programmer auto, the default):
#   st       - STM32_Programmer_CLI (STM32CubeProgrammer). Full features,
#              including option bytes. NOT fetchable in CI without an ST
#              account login, so it stays a local/workstation tool.
#   openocd  - OpenOCD (fetchable from the PlatformIO registry or distros,
#              no login): UID/flash-size reads, keys page read/erase/write.
#              Option bytes are skipped with a warning unless
#              --require-optionbytes is given (then it is a hard error).
#              One-time board prep with option bytes: run one local upload
#              with STM32CubeProgrammer installed (see docs/setup-tools.md).
#
# Register addresses are taken from the device CMSIS header
# (stm32l412xx.h): UID_BASE, FLASH_SIZE_DATA_REGISTER, DBGMCU_BASE.

import subprocess
import re
import sys
import os
import configparser
import uuid
import hashlib
import struct
import tempfile
import argparse
import shutil
import glob

#Default settings matching the STM32L412KB - 128 KB Flash Cortext
UID_ADDRESS_L4=0x1FFF7590
FLASH_SIZE_REGISTER=0x1FFF75E0     # stm32l412xx.h FLASH_SIZE_DATA_REGISTER
DBGMCU_IDCODE_REGISTER=0xE0042000  # stm32l412xx.h DBGMCU_BASE (IDCODE at +0)

DEV_ID_NAMES = {0x464: "STM32L41x"}
DEV_ID_CPUS  = {0x464: "Cortex-M4"}

DEVICES_LIST_FILE="config/devices.ini" #put into a subfolder so it can be put into a different git repo
PROGRAMMER="STM32_Programmer_CLI -c port=swd freq=480"
DEFAULT_FLASH_BASE=0x08000000
DEFAULT_FLASH_PAGE_SIZE=0x800

# resolved in main()
USE_ST = True
REQUIRE_OPTIONBYTES = False
_OC_BIN = None


def find_openocd():
    exe = shutil.which("openocd")
    if exe:
        return exe
    matches = sorted(glob.glob(
        os.path.expanduser("~/.platformio/packages/tool-openocd*/bin/openocd")))
    return matches[-1] if matches else None


def fatal(msg, code=-1):
    print("ERROR: " + msg)
    sys.exit(code)


def oc_run(cmds, exit_code=-1):
    """Run openocd with the ST-Link + STM32L4 config and the given -c
    commands; always terminates with shutdown."""
    if not _OC_BIN:
        fatal("openocd not found - install with "
              "'pio pkg install -g -t platformio/tool-openocd' (registry, "
              "no login) or 'apt install openocd'", exit_code)
    argv = [_OC_BIN,
            "-f", "interface/stlink.cfg",
            "-f", "target/stm32l4x.cfg",
            "-c", "transport select swd",
            "-c", "adapter speed 480",
            "-c", "init"]
    # NOTE: no `reset_config connect_assert_srst` - this harness has no
    # NRST wire and openocd then fails with "BUG: can't assert SRST" and
    # a corrupted state. Boards sleeping with NO_DEBUG_DURING_SLEEP must
    # be reset manually first (docs/setup-tools.md).
    for c in cmds:
        argv += ["-c", c]
    argv += ["-c", "shutdown"]
    print("openocd exec: " + " ".join("'%s'" % a for a in argv), flush=True)
    try:
        # openocd sends command results (mdw lines etc.) to stderr in this
        # build - capture both streams or the parser sees nothing
        return subprocess.check_output(argv, universal_newlines=True,
                                       stderr=subprocess.STDOUT)
    except subprocess.CalledProcessError as e:
        print("ERROR openocd: \n" + str(e.output))
        print("hint: board not attachable - it sleeps with the debug port "
              "disabled. Press RESET on the board right before running, or "
              "connect NRST on the SWD header (docs/setup-tools.md)")
        sys.exit(exit_code)


def oc_words(address, count):
    """Read `count` 32-bit words at `address` via openocd mdw."""
    out = oc_run(["mdw 0x%x %d" % (address, count)])
    words = []
    for line in out.split("\n"):
        line = line.strip()
        if ":" not in line:
            continue
        head, _, tail = line.partition(":")
        head = head.strip().lower()
        if not head.startswith("0x"):
            continue
        try:
            line_addr = int(head, 16)
        except ValueError:
            continue
        if line_addr != address + 4 * len(words):
            continue
        for tok in tail.split():
            tok = tok.lower()
            if tok.startswith("0x"):
                tok = tok[2:]
            if not tok or any(c not in "0123456789abcdef" for c in tok):
                continue
            words.append(int(tok, 16) & 0xFFFFFFFF)
            if len(words) == count:
                return words
    fatal("openocd mdw: short read at 0x%x (%d/%d words)"
          % (address, len(words), count), -1)


_oc_info_done = False


def oc_synth_mcu_info(dev):
    """Fill the MCU metadata (flash size / id / name / cpu) that the
    STM32CubeProgrammer backend used to parse from its text output."""
    global _oc_info_done
    if _oc_info_done:
        return
    _oc_info_done = True
    fsz = oc_words(FLASH_SIZE_REGISTER, 1)[0] & 0xFFFF
    if fsz == 0xFFFF:
        flash_bytes = 128 * 1024
    else:
        flash_bytes = fsz << 10
    dev_id = oc_words(DBGMCU_IDCODE_REGISTER, 1)[0] & 0xFFF
    lines = [
        "Flash size : %d KBytes" % (flash_bytes // 1024),
        "Device ID : 0x%x" % dev_id,
        "Device name : %s" % DEV_ID_NAMES.get(dev_id, "STM32(0x%x)" % dev_id),
        "Device CPU : %s" % DEV_ID_CPUS.get(dev_id, "unknown"),
    ]
    # extract_MCU_data expects the STM32CubeProgrammer wording
    dev.extract_MCU_data("\n".join(lines))


class lorawan_device:

    def __init__(self,
                 name,
                 uid_addr,
                 eeprom_address,
                 optionbytes = {},
                 flash_base=DEFAULT_FLASH_BASE,
                 flash_page_size=DEFAULT_FLASH_PAGE_SIZE):
        super().__init__()
        self.__name = name
        self.__uid_addr = uid_addr
        self.__eeprom_address = eeprom_address
        self.__optionbytes = optionbytes
        self.__flash_base = flash_base
        self.__flash_page_size = flash_page_size
        self.force = False  # set from --force: rewrite even identical data

    def program(self):

        #Read ini file - allow comments
        config = configparser.ConfigParser(comment_prefixes='/', allow_no_value=True)
        os.makedirs(os.path.dirname(DEVICES_LIST_FILE), exist_ok=True)
        config.read(DEVICES_LIST_FILE)

        #Check if the current device already known
        dev_uid = self.get_uid()
        print ("Detected device with UID "+dev_uid)

        if dev_uid not in config:
            print("Adding new device")
            config[dev_uid] = {}
        dev_config = config[dev_uid]

        #Create global section
        if "global" not in config:
            config["global"] = {}
        
        #Get the App EUI - if not set already we use a dummy so the file is created but it will not work
        global_appeui = config["global"].setdefault("appeui", hex(int(uuid.uuid4().hex,16) & 0xFFFFFFFFFFFFFFFF))

        #Store the passed device name so it can be identified in the file
        appeui = dev_config["name"] = self.__name
        
        #Get lorawan keys
        dev_uid_int = int(dev_uid, 16)
        deveui_str = dev_config.setdefault("deveui", hex(int(hashlib.sha256(dev_uid.encode('utf-8')).hexdigest()[:16],16)))
        deveui = int(deveui_str,16)
        appeui_str = dev_config.setdefault("appeui", global_appeui)
        appeui = int(appeui_str,16)
        appkey_str = dev_config.setdefault("appkey", hex(int(uuid.uuid4().hex,16)))
        appkey = int(appkey_str,16).to_bytes(16,byteorder='big')

        #Some info about the device
        dev_config["flash_size"] = hex(self.__flash_size)
        dev_config["MCU_ID"] = hex(self.__MCU_ID)
        dev_config["MCU"] = self.__MCU_name
        dev_config["CPU"] = self.__CPU_name
        dev_config["optionbytes"] = str(self.__optionbytes)

        #Struct for the lorawan keys to be stored in the last page of the device
        # 16 bytes: App key
        # 8 Keys: dev EUI
        # 8 Keys: app EUI (taken from global section)
        struct_data = struct.pack("<16BQQ", *(appkey), deveui , appeui)
        self.write_struct_data(struct_data)

        #Write optionbytes
        self.program_optionbytes()

        #Same devices file
        with open(DEVICES_LIST_FILE, 'w') as configfile:
            config.write(configfile)



    def read_data(self, address, length):
        if USE_ST:
            return self.__read_data_st(address, length)
        # openocd backend: the MCU info extraction happens once, mirroring
        # the side effect the STM32CubeProgrammer text output had
        oc_synth_mcu_info(self)
        if address % 4 == 0:
            base, offset = address, 0
        else:
            base, offset = address - (address % 4), address % 4
        raw = b""
        need = offset + length
        for w in oc_words(base, (need + 3) // 4):
            raw += struct.pack("<I", w)
        return raw[offset:offset + length]

    def __read_data_st(self, address, length):
        READ_DATA_CMD = PROGRAMMER + " -r8 "+hex(address)+" "+str(length)
        try:
            read_uid_output = subprocess.check_output(READ_DATA_CMD.split(" "),universal_newlines=True)
        except subprocess.CalledProcessError as e:
            print("ERROR1: \n"+e.output)
            sys.exit(-1)
        
        self.extract_MCU_data(read_uid_output)
        
        valueArray = bytearray()
        for read_address in range (address,address+length, 16):
            read_address_str = hex(read_address)[2:]
            for line in read_uid_output.split('\n'):
                if read_address_str in line.lower():
                    valueArr = line.split(" ")[2:]
                    valueArray += bytes.fromhex("".join(valueArr))
                    break
            else:
                print("ERROR2: \n"+read_uid_output)
                sys.exit(-2)

        
        return valueArray

    def write_page(self, address, data):

        assert( len(data) <= self.__flash_page_size)

        offset_in_page = address % self.__flash_page_size
        start_page = address - offset_in_page
        page_index = (start_page - self.__flash_base) // self.__flash_page_size

        #First read page we are going to modify
        old_page_data = self.read_data(start_page, self.__flash_page_size)
        old_data = old_page_data[offset_in_page : offset_in_page+len(data)]
        if (not self.force) and (data == old_data):
            print("data at "+hex(address)+" unchanged -> skipping write")
            return
        else:
            print("OLD DATA: "+old_data.hex())
            print("NEW DATA: "+data.hex())

        new_page_data = old_page_data[0:offset_in_page] + data + old_page_data[offset_in_page+len(data):]

        fp = tempfile.NamedTemporaryFile(delete=False, suffix=".bin")
        try:
            with fp:
                fp.write(new_page_data)
                fp.flush()
                if USE_ST:
                    WRITE_DATA_CMD = PROGRAMMER + " -e " + str(page_index) + ' -w "'+fp.name+'" '+hex(start_page)
                    print(WRITE_DATA_CMD, flush=True)
                    try:
                        _ = subprocess.check_output(WRITE_DATA_CMD.split(" "),universal_newlines=True)
                    except subprocess.CalledProcessError as e:
                        print("ERROR3: \n"+e.output)
                        sys.exit(-3)
                else:
                    cmds = [
                        "halt",  # flash ops require an already-halted target
                        "flash erase_address %s %s" % (hex(start_page),
                                                       hex(self.__flash_page_size)),
                        "flash write_image %s %s" % (fp.name, hex(start_page)),
                        "resume",  # flash ops halt the target; release it
                    ]
                    print("openocd: " + "; ".join(cmds), flush=True)
                    oc_run(cmds, exit_code=-3)
        finally:
            os.unlink(fp.name)


    def write_eeprom(self, address, data):
        if not USE_ST:
            fatal("write_eeprom is not supported with the openocd backend "
                  "(only used when eeprom_address != 0; no current env sets it)",
                  -9)

        #First read page we are going to modify
        old_data = self.read_data(address, len(data))
        if (data == old_data):
            print("data at "+hex(address)+" unchanged -> skipping write")
            return
        else:
            print("OLD DATA: "+old_data.hex())
            print("NEW DATA: "+data.hex())

        with tempfile.NamedTemporaryFile(suffix=".bin") as fp:
            fp.write(data)
            fp.flush()
            WRITE_DATA_CMD = PROGRAMMER + " -w "+fp.name+" "+hex(address)
            print(WRITE_DATA_CMD, flush=True)
            
            try:
                _ = subprocess.check_output(WRITE_DATA_CMD.split(" "),universal_newlines=True)
            except subprocess.CalledProcessError as e:
                print("ERROR3: \n"+e.output)
                sys.exit(-3)

    def get_uid(self):
        return self.read_data(self.__uid_addr, 12).hex()

    def write_struct_data(self, data):
        if self.__eeprom_address != 0:
            #Use EEPROM
            self.write_eeprom(self.__eeprom_address, data)
        else:
            #Use last flash page
            struct_address = self.__flash_base + self.__flash_size - self.__flash_page_size
            self.write_page(struct_address, data)


    def extract_MCU_data(self, programmer_output):

        for line in programmer_output.split('\n'):
            # CubeProg 2.24 says "NVM size"; older builds "Flash size"
            if re.search(r"(flash|memory|nvm).*(size|capacity)", line, re.I):
                mm = re.search(r"(\d+)\s*([KM]?)B", line.upper().replace("BYTES","B"))
                if not mm:
                    raise NameError("Unrecognised flash size: " + line.strip())
                kb = int(mm.group(1)) * (1024 if mm.group(2) in ("M",) else 1)
                if kb not in (64, 128):
                    if mm.group(2) in ("K", ""):
                        kb = int(mm.group(1))  # columna en KB
                    if kb not in (64, 128):
                        raise NameError("Unrecognised flash size: " + line.strip())
                self.__flash_size = kb * 1024
            if "Device ID" in line:
                self.__MCU_ID = int(line.split(":")[1].strip(),16)
            if "Device name" in line:
                self.__MCU_name = line.split(":")[1].strip()
            if "Device CPU" in line:
                self.__CPU_name = line.split(":")[1].strip()

    def program_optionbytes(self):
        if (len(self.__optionbytes.keys()) == 0):
            return #No option bytes to set

        if not USE_ST:
            if REQUIRE_OPTIONBYTES:
                fatal("option bytes requested but the openocd backend is "
                      "active and STM32_Programmer_CLI was not found. "
                      "Do the one-time board prep locally (docs/setup-tools.md "
                      "or run with STM32CubeProgrammer installed).", -1)
            print("WARNING: option bytes NOT applied with openocd backend "
                  "(%s) - skipped on purpose" % str(self.__optionbytes))
            print("         first-time board prep needs STM32CubeProgrammer, "
                  "see docs/setup-tools.md")
            return

        #Read option bytes
        READ_OPTIONBYTES_CMD = PROGRAMMER + " --optionbytes displ"
        try:
            read_optionbytes_output = subprocess.check_output(READ_OPTIONBYTES_CMD.split(" "),universal_newlines=True)
        except subprocess.CalledProcessError as e:
            print("ERROR4: \n"+e.output)
            sys.exit(-1)
        
        write_optionbytes = ""
        for (option, value) in self.__optionbytes.items():
            for line in read_optionbytes_output.split('\n'):
                if option in line:
                    #Found option
                    if value.lower() in line.lower():
                        print ("Option byte "+option+ " already set to "+value+" -> skipping set")
                    else:
                        write_optionbytes += " --optionbytes "+option+"="+value
                    break
            else:
                print("Option "+option+" not found in: \n"+read_optionbytes_output)
                sys.exit(-1)#Read option bytes
        
        if (len(write_optionbytes) == 0):
            return #Nothing to change
        
        for i in range(2):
            WRITE_OPTIONBYTES_CMD = PROGRAMMER + write_optionbytes
            print(WRITE_OPTIONBYTES_CMD)
            try:
                read_optionbytes_output = subprocess.check_output(WRITE_OPTIONBYTES_CMD.split(" "),universal_newlines=True)
                break
            except subprocess.CalledProcessError as e:
                print("ERROR5: \n"+e.output)
        else:
            sys.exit(-1)
        
        


################################################


parser = argparse.ArgumentParser(
    description='Init stm32 lorawan device keys',
    epilog='Programmer backends: "st" needs STM32CubeProgrammer (local, ST '
           'login to obtain); "openocd" needs only OpenOCD '
           "(pio pkg install -g -t platformio/tool-openocd, no login) but "
           'cannot set option bytes. Default: auto (st when on PATH).')
parser.add_argument('--name', dest='name', default="noname",
                   help='name to be added to '+DEVICES_LIST_FILE)
parser.add_argument('--uid_address', dest='uid_address', default=hex(UID_ADDRESS_L4),
                   help='address in flash for UID')
parser.add_argument('--eeprom_address', dest='eeprom_address', default='0',
                   help='address in flash for EEPROM (0 = keys go to the last flash page)')
parser.add_argument('--optionbytes', dest='optionbytes', default={},
                    action = type('', (argparse.Action, ), dict(__call__ = lambda a, p, n, v, o: getattr(n, a.dest).update(dict([v.split('=')])))),
                    help='Optionbytes to set')
parser.add_argument('--programmer', dest='programmer',
                    choices=('auto', 'st', 'openocd'), default='auto',
                    help='flash backend (default: auto = st when '
                         'STM32_Programmer_CLI is on PATH, else openocd)')
parser.add_argument('--require-optionbytes', dest='require_optionbytes',
                    action='store_true',
                    help='fail instead of skipping option bytes when the '
                         'active backend cannot write them')
parser.add_argument('--force', dest='force', action='store_true',
                    help='rewrite the keys page even when the content is '
                         'unchanged (test/recovery use; one extra erase '
                         'cycle)')


args = parser.parse_args()

print("name: "+args.name)
print("uid_address: "+args.uid_address)
print("eeprom_address: "+args.eeprom_address)
print("optionbytes: "+str(args.optionbytes))

# resolve backend
_OC_BIN = find_openocd()
if args.programmer == "st":
    if not shutil.which("STM32_Programmer_CLI"):
        fatal("--programmer=st but STM32_Programmer_CLI is not on PATH", -1)
    USE_ST = True
elif args.programmer == "openocd":
    if not _OC_BIN:
        fatal("--programmer=openocd but openocd was not found - install "
              "with 'pio pkg install -g -t platformio/tool-openocd' or "
              "'apt install openocd'", -1)
    USE_ST = False
else:  # auto
    USE_ST = shutil.which("STM32_Programmer_CLI") is not None
    if not USE_ST and not _OC_BIN:
        fatal("no flash backend available: install STM32CubeProgrammer "
              "(ST login, workstation only) or OpenOCD "
              "('pio pkg install -g -t platformio/tool-openocd' / "
              "'apt install openocd')", -1)
REQUIRE_OPTIONBYTES = args.require_optionbytes
print("programmer backend: " + ("st (STM32_Programmer_CLI)" if USE_ST
                                else "openocd (%s)" % _OC_BIN))

device = lorawan_device(args.name,
                        uid_addr = int(args.uid_address, 0),
                        eeprom_address = int(args.eeprom_address, 0),
                        optionbytes = args.optionbytes)
device.force = args.force
device.program()
print ("Device Lorawan keys loaded")
