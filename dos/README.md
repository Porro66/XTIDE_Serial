COMDRV — Dual-Unit Serial Block Device Driver for MS-DOS (v4.9)

COMDRV.SYS is a lightweight, single-instance MS-DOS block device driver (~2.6 KB resident, 0 KB conventional RAM when loaded via DEVICEHIGH=) that mounts up to two virtual drives (U0 Master and U1 Slave) over a standard RS-232 serial port (COM1–COM4) using the XTIDE Universal BIOS SerialServer protocol (with Fletcher-16 error detection) on an ESP8266 XTIDE-SD server.

Key Features

• Dual-Unit Support (U0 & U1): Mounts Master (U0) and Slave (U1) HDD or floppy disk images simultaneously over a single serial port (9600 to 115200 bps).
• Custom Drive Letter Assignment (/L0: & /L1:): Assigns arbitrary drive letters (such as S: and T:) directly via CONFIG.SYS without requiring SUBST or LASTDRIVE workarounds.
• True Hot-Plugging & Post-Boot Mounting: Boots cleanly in under a second even when the ESP8266 is detached or has one or both slots unmounted. Attach the device or mount an image anytime and press Ctrl+Alt+R to reload the partition table, BPB, and root directory on the next access without rebooting.
• Built-In Non-Intrusive Hotkeys:
	• Ctrl+Alt+R (Refresh): Marks all COMDRV units dirty (UnitDirty) and invalidates their Drive Parameter Blocks (DPBs) so MS-DOS reloads the BPB and directory after hot-plugging or swapping images on the ESP8266 OLED menu. (In Norton/Volkov Commander, press Ctrl+R afterward to re-read the active panel.)
	• Ctrl+Alt+I (Status Bar): Probes U0 and U1 (0xA0 INQUIRE) and displays a single-line VGA status bar on row 0 without disturbing text editors, file managers, or games.
• Physical Floppy Coexistence: Exposes mounted floppy images to MS-DOS with a fixed-disk BPB media descriptor (0F8h) while preserving CHS addressing on the wire—allowing S: and T: to run floppy images alongside two real physical floppy drives (A: and B:) without phantom-drive conflicts.
• Fast Unmounted-Slot Detection: Pre-checks slot presence via 0xA0 INQUIRE (~2 ms) before sector I/O so accessing an ejected or unmounted drive triggers MS-DOS's Not ready — Abort, Retry, Fail? prompt immediately without hanging.
• XTIDE SerialServer Engine: Uses the proven XTIDE SerialServer_SendReceive engine with Fletcher-16 checksum verification, multi-sector transfers (up to 128 sectors per chunk), and automatic MBR partition parsing (FAT12 / FAT16).

Building from Source (MASM 5.10+)

Assemble, link, and convert COMDRV.ASM into COMDRV.SYS under MS-DOS or DOSBox:
bat
MASM COMDRV.ASM;
LINK COMDRV.OBJ;
EXE2BIN COMDRV.EXE COMDRV.SYS
DEL COMDRV.OBJ COMDRV.EXE
Use code with caution.
Note: LINK will display LINK : warning L4038: program has no starting address. This is expected for MS-DOS .SYS device drivers, which begin at offset 0000h with an 18-byte device header rather than a CS:IP entry point.

Installation (CONFIG.SYS)

Ensure LASTDRIVE=Z is set in CONFIG.SYS if assigning high drive letters like S: and T:, then load COMDRV.SYS (preferably into upper memory with DEVICEHIGH=):
ini
LASTDRIVE=Z
DEVICEHIGH=C:\DOS\COMDRV.SYS /P:COM1 /B:115200 /L0:S /L1:T
Use code with caution.

Command-Line Switches


Switch	Description	Default
/P:COM1..COM4
	Serial port by BIOS name (COM1, COM2, COM3, COM4)	COM1 (03F8h)
/P:XXXX
	Serial port by 4-digit hex I/O base address (e.g., /P:03F8, /P:02E8)	03F8h
/B:RATE
	Baud rate: 9600, 28800, 57600, or 115200	9600
/L0:X (or /L:X)
	Assign Master (U0) to drive letter X: (A–Z)	Next sequential drive
/L1:Y
	Assign Slave (U1) to drive letter Y: (A–Z)	Next sequential drive

• Single-unit mode: If only /L0:S is specified (and /L1: is omitted), only Master (U0) is mounted. If only /L1:T is specified, only Slave (U1) is mounted. If neither is specified, both U0 and U1 are mounted using MS-DOS's next available drive letters.
• Duplicate guard: If /L0: and /L1: specify the same drive letter, COMDRV.SYS prints a warning and falls back to the next sequential drive letter for U1.

Hotkeys & Daily Workflow


Hotkey	Action
Ctrl+Alt+R
	Marks COMDRV units dirty and invalidates DPBs so the next drive access reloads a newly mounted or hot-plugged image
Ctrl+Alt+I
	Queries the ESP8266 and renders a 1-line status bar on row 0 showing port base and mounted U0/U1 drive models


Hot-Swapping or Hot-Plugging an Image

1. Attach the ESP8266 XTIDE-SD device or select/mount a new .IMG file on the OLED menu.
2. Press Ctrl+Alt+R on the DOS keyboard (a blue confirmation bar appears at the top of the screen).
3. Access S: or T: (DIR S:, or press Ctrl+R inside Norton/Volkov Commander).

Wire Protocol Summary

COMDRV.SYS communicates with the ESP8266 using standard XTIDE SerialServer 8-byte command packets (6 command bytes + 2 Fletcher-16 checksum bytes) at 8-N-1:
• 0xA0 (INQUIRE): Probes unit presence (SectorBuf & 0x0002), CHS geometry, LBA28 capability, and ATA model string.
• 0xA2 (READ): Reads 1–128 512-byte sectors per packet with per-sector Fletcher-16 verification and 1-byte ACK handshaking.
• 0xA3 (WRITE): Writes 1–128 512-byte sectors per packet with per-sector Fletcher-16 echo verification.
