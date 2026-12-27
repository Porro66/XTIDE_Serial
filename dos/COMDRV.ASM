; ============================================================================
;  COMDRV.ASM - Single-Instance Dual-Unit MS-DOS Block Device Driver (v4.9)
;  Includes Built-in Hotkeys: Ctrl+Alt+R (Refresh) & Ctrl+Alt+I (Status Bar)
;  Supports Hot-Plugging / Post-Boot Mounting Even If Detached at Boot
;  Build: MASM COMDRV.ASM; -> LINK COMDRV.OBJ; -> EXE2BIN COMDRV.EXE COMDRV.SYS
;  Switches: /P:COM1..4 (or /P:03F8), /B:9600|28800|57600|115200, /L0:S, /L1:T
; ============================================================================

        .386

CODE    SEGMENT USE16 PUBLIC 'CODE'
        ASSUME  CS:CODE, DS:CODE, ES:NOTHING

        ORG     0000h

; ----------------------------------------------------------------------------
; DOS Device Driver Header (18 bytes)
; ----------------------------------------------------------------------------
NextDev         DD      0FFFFFFFFh      ; -1 = last driver in chain
Attr            DW      0802h           ; Block device: 32-bit LBA (0002h) + Open/Close/Removable (0800h)
StratPtr        DW      OFFSET Strategy ; Offset to Strategy routine
IntrPtr         DW      OFFSET Interrupt; Offset to Interrupt routine
NumUnits        DB      2               ; Up to 2 logical units (U0 = Master, U1 = Slave)
DevName         DB      7 DUP (0)       ; Reserved for block devices

; Fixed offset 0012h: Signature & Version tag for COMCTL.COM detection
DrvSig          DB      'COMDRV', 04h, 09h

; ----------------------------------------------------------------------------
; Driver Resident Data (Fixed offsets: ReqHdrPtr=001Ah, ComBase=001Eh, BaudDiv=0020h)
; ----------------------------------------------------------------------------
ReqHdrPtr       DD      ?
ComBase         DW      03F8h           ; Default COM1 (03F8h)
BaudDiv         DW      12              ; Default 9600 bps (115200 / 9600 = 12)
ActiveHwUnit    DB      00h             ; Hardware unit for current packet (0=U0, 1=U1)
FirstOrigDrive  DB      0FFh            ; First sequential drive assigned by DOS
OldInt21        DD      0               ; Saved INT 21h vector for one-shot relocation
CurBufOff       DW      0               ; Current DMA buffer offset for multi-chunk I/O
ErrReturnSP     DW      0               ; Exact SP snapshot for instant error recovery
PollMaxLoops    DD      80000           ; Fast boot probe timeout; raised to 350000 at runtime

; Hotkey & Safe-DOS Deferral State
OldInt09        DD      0               ; Saved INT 09h keyboard vector
OldInt1C        DD      0               ; Saved INT 1Ch timer tick vector
OldInt28        DD      0               ; Saved INT 28h DOS idle vector
InDosPtr        DD      0               ; Far pointer to DOS InDOS flag (INT 21h / AH=34h)
PendingHotkey   DB      0               ; 0=None, 1=Refresh (Ctrl+Alt+R), 2=Info (Ctrl+Alt+I)
HotkeyBusy      DB      0               ; Re-entrancy guard

; Per-Logical-Unit State (Index 0 = Logical Unit 0, Index 1 = Logical Unit 1)
LogToHwUnit     DB      00h, 01h        ; Maps DOS logical unit -> ESP8266 unit (0 or 1)
UnitPresent     DB      00h, 00h        ; 1 if configured & active
UnitDirty       DB      01h, 01h        ; 1 = needs BuildBPB on next MediaCheck (cleared by BuildBPB)
UnitUseLba      DB      01h, 01h        ; 1 = LBA28 (HDD), 0 = CHS (Floppy)
UnitTargetDrv   DB      0FFh, 0FFh      ; Requested drive letter (0=A..25=Z, 0FFh=auto)
UnitOrigDrv     DB      0FFh, 0FFh      ; Sequential drive assigned by DOS
UnitSecPerTrack DW      18, 18
UnitNumHeads    DW      2, 2
UnitPartOffset  DD      0, 0            ; Starting LBA of active FAT partition

; Per-Logical-Unit 25-byte BPB Tables (Default 1.44 MB BPB until probed)
BpbUnit0:
BytesPerSec0    DW      512
SecPerClus0     DB      1
ResSectors0     DW      1
NumFATs0        DB      2
RootEntries0    DW      224
TotalSec16_0    DW      2880
MediaDesc0      DB      0F8h
SecPerFAT0      DW      9
SecPerTrack0    DW      18
NumHeads0       DW      2
HiddenSec0      DD      0
TotalSec32_0    DD      0

BpbUnit1:
BytesPerSec1    DW      512
SecPerClus1     DB      1
ResSectors1     DW      1
NumFATs1        DB      2
RootEntries1    DW      224
TotalSec16_1    DW      2880
MediaDesc1      DB      0F8h
SecPerFAT1      DW      9
SecPerTrack1    DW      18
NumHeads1       DW      2
HiddenSec1      DD      0
TotalSec32_1    DD      0

BPB_PtrArray    DW      OFFSET BpbUnit0
                DW      OFFSET BpbUnit1

SectorBuf       DB      512 DUP (0)
CmdBlock        DB      6 DUP (0)       ; 6-byte SerialServer_Command structure

; 80-character VGA Row 0 Status Bar Buffer
OsdBar          DB      80 DUP (' ')
OsdRefreshStr   DB      '[COMDRV] DPBs invalidated - next access reloads swapped image      '
OsdNoMountStr   DB      'Not mounted'

; Private 512-byte driver stack (protects MS-DOS 128-byte DiskStack)
SavedSS         DW      0
SavedSP         DW      0
DrvStack        DB      512 DUP (0)
DrvStackTop     LABEL   WORD

; Dedicated 256-byte stack for Hotkey handler (never collides with DrvStack)
HkSavedSS       DW      0
HkSavedSP       DW      0
HkStack         DB      256 DUP (0)
HkStackTop      LABEL   WORD

; ----------------------------------------------------------------------------
; Strategy Routine: Saves ES:BX (Request Header address)
; ----------------------------------------------------------------------------
Strategy        PROC    FAR
        MOV     WORD PTR CS:[ReqHdrPtr], BX
        MOV     WORD PTR CS:[ReqHdrPtr+2], ES
        RET
Strategy        ENDP

; ----------------------------------------------------------------------------
; Interrupt Routine: Dispatches command on private 512-byte stack
; ----------------------------------------------------------------------------
Interrupt       PROC    FAR
        CLI
        MOV     CS:[SavedSS], SS
        MOV     CS:[SavedSP], SP
        PUSH    CS
        POP     SS
        MOV     SP, OFFSET DrvStackTop
        STI

        PUSHA
        PUSH    DS
        PUSH    ES

        PUSH    CS
        POP     DS
        CLD

        LES     DI, [ReqHdrPtr]         ; ES:DI -> Request Header
        MOV     BL, ES:[DI+2]           ; Command code
        XOR     BH, BH

        CMP     BX, 16
        JA      Cmd_Unknown

        SHL     BX, 1
        CALL    WORD PTR [DispatchTbl + BX]
        JMP     SHORT Intr_Done

Cmd_Unknown:
        LES     DI, [ReqHdrPtr]
        MOV     WORD PTR ES:[DI+3], 8103h

Intr_Done:
        POP     ES
        POP     DS
        POPA

        CLI
        MOV     SS, CS:[SavedSS]
        MOV     SP, CS:[SavedSP]
        STI
        RET
Interrupt       ENDP

; ----------------------------------------------------------------------------
; Command Dispatch Table (Commands 0 through 16)
; ----------------------------------------------------------------------------
DispatchTbl     DW      OFFSET Cmd_Init         ; 0: Init
                DW      OFFSET Cmd_MediaCheck   ; 1: Media Check
                DW      OFFSET Cmd_BuildBPB     ; 2: Build BPB
                DW      OFFSET Cmd_Success      ; 3: IOCTL Input
                DW      OFFSET Cmd_Read         ; 4: Input (Read)
                DW      OFFSET Cmd_Success      ; 5: Non-destructive Read
                DW      OFFSET Cmd_Success      ; 6: Input Status
                DW      OFFSET Cmd_Success      ; 7: Input Flush
                DW      OFFSET Cmd_Write        ; 8: Output (Write)
                DW      OFFSET Cmd_Write        ; 9: Output with Verify
                DW      OFFSET Cmd_Success      ; 10: Output Status
                DW      OFFSET Cmd_Success      ; 11: Output Flush
                DW      OFFSET Cmd_Success      ; 12: IOCTL Output
                DW      OFFSET Cmd_Success      ; 13: Device Open
                DW      OFFSET Cmd_Success      ; 14: Device Close
                DW      OFFSET Cmd_Removable    ; 15: Removable Media
                DW      OFFSET Cmd_Success      ; 16: Output Until Busy

; ----------------------------------------------------------------------------
; Helper: Validate Logical Unit from Request Header (ES:DI+1) -> BX = 0 or 1
; ----------------------------------------------------------------------------
SelectLogicalUnit PROC  NEAR
        LES     DI, [ReqHdrPtr]
        MOV     BL, ES:[DI+1]
        XOR     BH, BH
        CMP     BL, [NumUnits]
        JAE     SLU_Invalid
        CMP     BYTE PTR [UnitPresent + BX], 0
        JE      SLU_Invalid
        MOV     AL, [LogToHwUnit + BX]
        MOV     [ActiveHwUnit], AL
        CLC
        RET
SLU_Invalid:
        STC
        RET
SelectLogicalUnit ENDP

; ----------------------------------------------------------------------------
; Helper: Pack [ComBase] and [BaudDiv] into DX for SerialServer_SendReceive
; DX = (BaudDiv << 8) | (ComBase >> 2)
; ----------------------------------------------------------------------------
GetPackedPortBaud PROC  NEAR
        MOV     DX, [ComBase]
        SHR     DX, 2
        MOV     AX, [BaudDiv]
        MOV     DH, AL
        RET
GetPackedPortBaud ENDP

; ----------------------------------------------------------------------------
; Command 1: MEDIA CHECK
; Returns 0FFh (-1 = Media CHANGED) when UnitDirty[BX] == 1 so DOS calls
; Cmd_BuildBPB to load the newly mounted image's BPB & partition offset;
; otherwise returns 1 (Not Changed) so open-file copies never fail.
; ----------------------------------------------------------------------------
Cmd_MediaCheck  PROC    NEAR
        CALL    SelectLogicalUnit
        JC      MC_NotReady
        LES     DI, [ReqHdrPtr]
        CMP     BYTE PTR [UnitDirty + BX], 0
        JNE     MC_Changed
        MOV     BYTE PTR ES:[DI+14], 1    ; 1 = Media NOT changed
        MOV     WORD PTR ES:[DI+3], 0100h
        RET
MC_Changed:
        MOV     BYTE PTR ES:[DI+14], 0FFh ; -1 = Media CHANGED -> triggers BuildBPB!
        MOV     WORD PTR ES:[DI+3], 0100h
        RET
MC_NotReady:
        LES     DI, [ReqHdrPtr]
        MOV     BYTE PTR ES:[DI+14], 0FFh
        MOV     WORD PTR ES:[DI+3], 8102h
        RET
Cmd_MediaCheck  ENDP

; ----------------------------------------------------------------------------
; Command 2: BUILD BPB
; ----------------------------------------------------------------------------
Cmd_BuildBPB    PROC    NEAR
        CALL    SelectLogicalUnit
        JC      BB_NotReady

        PUSH    BX
        CALL    FetchRemoteBpbForLogUnit
        POP     BX
        LES     DI, [ReqHdrPtr]
        JC      BB_NotReady

        MOV     BYTE PTR [UnitDirty + BX], 0 ; BPB is now fresh!

        MOV     AX, OFFSET BpbUnit0
        OR      BX, BX
        JZ      BB_SetPtr
        MOV     AX, OFFSET BpbUnit1
BB_SetPtr:
        MOV     WORD PTR ES:[DI+18], AX
        MOV     WORD PTR ES:[DI+20], CS
        MOV     WORD PTR ES:[DI+3], 0100h
        RET
BB_NotReady:
        LES     DI, [ReqHdrPtr]
        MOV     WORD PTR ES:[DI+3], 8102h
        RET
Cmd_BuildBPB    ENDP

; ----------------------------------------------------------------------------
; ProbeRemoteUnit: Sends XTIDE 0xA0 INQUIRE via SerialServer_SendReceive
; ----------------------------------------------------------------------------
ProbeRemoteUnit PROC    NEAR
        MOV     BYTE PTR [CmdBlock], 0A0h       ; Command 0xA0 (Inquire, bit 0 = 0 -> read)
        MOV     AL, 0A0h
        CMP     BYTE PTR [ActiveHwUnit], 0
        JE      PRU_U0
        MOV     AL, 0B0h
PRU_U0:
        MOV     [CmdBlock + 1], AL
        MOV     BYTE PTR [CmdBlock + 2], 01h    ; 1 sector
        MOV     BYTE PTR [CmdBlock + 3], 01h
        MOV     BYTE PTR [CmdBlock + 4], 0FEh
        MOV     BYTE PTR [CmdBlock + 5], 0Ch

        PUSH    CS
        POP     ES
        MOV     SI, OFFSET SectorBuf
        MOV     BP, OFFSET CmdBlock
        CALL    GetPackedPortBaud
        CALL    SerialServer_SendReceive
        JC      PRU_Fail

        TEST    WORD PTR [SectorBuf + 316], 0002h
        JZ      PRU_Fail

        CLC
        RET
PRU_Fail:
        STC
        RET
ProbeRemoteUnit ENDP

; ----------------------------------------------------------------------------
; FetchRemoteBpbForLogUnit
; ----------------------------------------------------------------------------
FetchRemoteBpbForLogUnit PROC NEAR
        PUSH    BX
        CALL    ProbeRemoteUnit
        POP     BX
        JC      FRB_Fail

        MOV     SI, BX
        SHL     SI, 1

        MOV     AX, WORD PTR [SectorBuf + 6]
        OR      AX, AX
        JNZ     FRB_HeadsOk
        MOV     AX, 16
FRB_HeadsOk:
        MOV     [UnitNumHeads + SI], AX

        MOV     AX, WORD PTR [SectorBuf + 12]
        OR      AX, AX
        JNZ     FRB_SptOk
        MOV     AX, 63
FRB_SptOk:
        MOV     [UnitSecPerTrack + SI], AX

        MOV     AX, WORD PTR [SectorBuf + 316]
        SHL     AL, 1
        TEST    AL, 10h
        JNZ     FRB_IsFloppy
        TEST    WORD PTR [SectorBuf + 98], 0200h
        JZ      FRB_IsFloppy
        MOV     BYTE PTR [UnitUseLba + BX], 1
        JMP     SHORT FRB_ReadSec0
FRB_IsFloppy:
        MOV     BYTE PTR [UnitUseLba + BX], 0

FRB_ReadSec0:
        MOV     SI, BX
        SHL     SI, 2
        MOV     DWORD PTR [UnitPartOffset + SI], 0

        PUSH    BX
        XOR     EAX, EAX
        MOV     CX, 1
        PUSH    CS
        POP     ES
        MOV     SI, OFFSET SectorBuf
        MOV     DL, 0A2h                        ; Read
        CALL    TransferSectorsForUnit
        POP     BX
        JC      FRB_Fail

        CMP     WORD PTR [SectorBuf + 11], 512
        JNE     FRB_CheckMbr
        CMP     BYTE PTR [SectorBuf + 13], 0
        JE      FRB_CheckMbr
        MOV     AL, [SectorBuf + 16]
        CMP     AL, 1
        JB      FRB_CheckMbr
        CMP     AL, 2
        JA      FRB_CheckMbr
        JMP     SHORT FRB_CopyBpb

FRB_CheckMbr:
        CMP     WORD PTR [SectorBuf + 510], 0AA55h
        JNE     FRB_Fail

        XOR     EAX, EAX
        MOV     SI, OFFSET SectorBuf + 446
        MOV     CX, 4
FRB_PartLoop:
        CMP     BYTE PTR [SI + 4], 0
        JE      FRB_NextPart
        OR      EAX, EAX
        JZ      FRB_TakePart
        CMP     BYTE PTR [SI], 80h
        JNE     FRB_NextPart
FRB_TakePart:
        MOV     EAX, DWORD PTR [SI + 8]
FRB_NextPart:
        ADD     SI, 16
        LOOP    FRB_PartLoop

        OR      EAX, EAX
        JZ      FRB_Fail

        MOV     SI, BX
        SHL     SI, 2
        MOV     [UnitPartOffset + SI], EAX

        PUSH    BX
        MOV     CX, 1
        PUSH    CS
        POP     ES
        MOV     SI, OFFSET SectorBuf
        MOV     DL, 0A2h
        CALL    TransferSectorsForUnit
        POP     BX
        JC      FRB_Fail

        CMP     WORD PTR [SectorBuf + 11], 512
        JNE     FRB_Fail

FRB_CopyBpb:
        PUSH    CS
        POP     ES
        MOV     SI, OFFSET SectorBuf + 11
        MOV     DI, OFFSET BpbUnit0
        OR      BX, BX
        JZ      FRB_DoCopy
        MOV     DI, OFFSET BpbUnit1
FRB_DoCopy:
        PUSH    DI
        CLD
        MOV     CX, 25
        REP     MOVSB
        POP     DI

        ; Force Fixed-Disk media descriptor (0F8h) in DOS BPB so floppy images
        ; mount cleanly as logical drives without conflicting with real A:/B: floppies
        MOV     BYTE PTR [DI + 10], 0F8h

        MOV     SI, BX
        SHL     SI, 2
        MOV     EAX, [UnitPartOffset + SI]
        MOV     DWORD PTR [DI + 21], EAX
        CLC
        RET

FRB_Fail:
        STC
        RET
FetchRemoteBpbForLogUnit ENDP

; ----------------------------------------------------------------------------
; Command 4: INPUT (READ SECTORS)
; ----------------------------------------------------------------------------
Cmd_Read        PROC    NEAR
        CALL    SelectLogicalUnit
        JC      RD_Err

        ; Fast 2ms check via 0xA0 INQUIRE: aborts immediately if slot is unmounted
        PUSH    BX
        CALL    ProbeRemoteUnit
        POP     BX
        JC      RD_Err

        LES     DI, [ReqHdrPtr]
        MOV     CX, ES:[DI+18]
        OR      CX, CX
        JZ      RD_Ok

        MOVZX   EAX, WORD PTR ES:[DI+20]
        CMP     AX, 0FFFFh
        JNE     RD_AddPart
        MOV     EAX, DWORD PTR ES:[DI+26]

RD_AddPart:
        MOV     SI, BX
        SHL     SI, 2
        ADD     EAX, [UnitPartOffset + SI]
        LES     SI, ES:[DI+14]
        MOV     DL, 0A2h                        ; SerialServer Read (bit 0 = 0)
        CALL    TransferSectorsForUnit
        JC      RD_Err

RD_Ok:
        LES     DI, [ReqHdrPtr]
        MOV     WORD PTR ES:[DI+3], 0100h
        RET

RD_Err:
        LES     DI, [ReqHdrPtr]
        MOV     WORD PTR ES:[DI+18], 0
        MOV     WORD PTR ES:[DI+3], 8102h
        RET
Cmd_Read        ENDP

; ----------------------------------------------------------------------------
; Command 8 & 9: OUTPUT (WRITE SECTORS)
; ----------------------------------------------------------------------------
Cmd_Write       PROC    NEAR
        CALL    SelectLogicalUnit
        JC      WR_Err

        ; Fast 2ms check via 0xA0 INQUIRE: aborts immediately if slot is unmounted
        PUSH    BX
        CALL    ProbeRemoteUnit
        POP     BX
        JC      WR_Err

        LES     DI, [ReqHdrPtr]
        MOV     CX, ES:[DI+18]
        OR      CX, CX
        JZ      WR_Ok

        MOVZX   EAX, WORD PTR ES:[DI+20]
        CMP     AX, 0FFFFh
        JNE     WR_AddPart
        MOV     EAX, DWORD PTR ES:[DI+26]

WR_AddPart:
        MOV     SI, BX
        SHL     SI, 2
        ADD     EAX, [UnitPartOffset + SI]
        LES     SI, ES:[DI+14]
        MOV     DL, 0A3h                        ; SerialServer Write (bit 0 = 1)
        CALL    TransferSectorsForUnit
        JC      WR_Err

WR_Ok:
        LES     DI, [ReqHdrPtr]
        MOV     WORD PTR ES:[DI+3], 0100h
        RET

WR_Err:
        LES     DI, [ReqHdrPtr]
        MOV     WORD PTR ES:[DI+18], 0
        MOV     WORD PTR ES:[DI+3], 8102h
        RET
Cmd_Write       ENDP

Cmd_Removable   PROC    NEAR
        MOV     WORD PTR ES:[DI+3], 0300h
        RET
Cmd_Removable   ENDP

Cmd_Success     PROC    NEAR
        MOV     WORD PTR ES:[DI+3], 0100h
        RET
Cmd_Success     ENDP

; ============================================================================
; TransferSectorsForUnit: Splits CX sectors into <=128-sector chunks and calls
; XTIDE SerialServer_SendReceive.
; ============================================================================
TransferSectorsForUnit PROC NEAR
        MOV     [CurBufOff], SI

TSU_ChunkLoop:
        OR      CX, CX
        JZ      TSU_Done

        MOV     DI, CX
        CMP     DI, 128
        JBE     TSU_CountOk
        MOV     DI, 128
TSU_CountOk:
        PUSH    BX
        PUSH    CX
        PUSH    DX
        PUSH    DI
        PUSH    EAX

        MOV     [CmdBlock], DL
        MOV     AX, DI
        MOV     [CmdBlock + 2], AL

        POP     EAX
        PUSH    EAX
        MOV     ESI, EAX

        CMP     BYTE PTR [UnitUseLba + BX], 0
        JE      TSU_ChsMode

        ; LBA28 Mode
        MOV     EAX, ESI
        SHR     EAX, 24
        AND     AL, 0Fh
        OR      AL, 40h
        CMP     BYTE PTR [ActiveHwUnit], 0
        JE      TSU_LbaU0
        OR      AL, 10h
TSU_LbaU0:
        MOV     [CmdBlock + 1], AL
        MOV     EAX, ESI
        MOV     [CmdBlock + 3], AL
        MOV     [CmdBlock + 4], AH
        SHR     EAX, 16
        MOV     [CmdBlock + 5], AL
        JMP     SHORT TSU_Exec

TSU_ChsMode:
        MOV     SI, BX
        SHL     SI, 1

        XOR     EDX, EDX
        MOVZX   ECX, WORD PTR [UnitSecPerTrack + SI]
        DIV     ECX
        INC     DL
        MOV     [CmdBlock + 3], DL

        XOR     EDX, EDX
        MOVZX   ECX, WORD PTR [UnitNumHeads + SI]
        DIV     ECX
        MOV     [CmdBlock + 4], AL
        MOV     [CmdBlock + 5], AH

        MOV     AL, DL
        AND     AL, 0Fh
        CMP     BYTE PTR [ActiveHwUnit], 0
        JE      TSU_ChsU0
        OR      AL, 10h
TSU_ChsU0:
        MOV     [CmdBlock + 1], AL

TSU_Exec:
        MOV     SI, [CurBufOff]
        MOV     BP, OFFSET CmdBlock
        CALL    GetPackedPortBaud
        CALL    SerialServer_SendReceive
        JC      TSU_ExecFail

        POP     EAX
        POP     DI
        POP     DX
        POP     CX
        POP     BX

        MOVZX   ESI, DI
        ADD     EAX, ESI
        MOV     SI, DI
        SHL     SI, 9
        ADD     [CurBufOff], SI

        SUB     CX, DI
        JMP     TSU_ChunkLoop

TSU_ExecFail:
        ADD     SP, 10
        STC
        RET

TSU_Done:
        CLC
        RET
TransferSectorsForUnit ENDP

; ============================================================================
; Verbatim XTIDE Universal BIOS SerialServer_SendReceive Engine (MASM 5.10 Clean)
; ============================================================================
SerialServer_SendReceive PROC NEAR
        PUSH    SI
        PUSH    DI
        PUSH    BP
        MOV     [ErrReturnSP], SP       ; Exact SP snapshot for instant error recovery

        MOV     CH, DH
        XOR     DH, DH
        SHL     DX, 2

        MOV     AL, [BP+2]              ; bSectorCount
        MOV     AH, [BP+0]              ; bCommand (bit 0: 0=Read, 1=Write)

        PUSH    AX
        PUSH    AX

        CLD

        ; Initialize UART (exact SerialServer.asm sequence)
        MOV     BL, DL
        MOV     AL, 83h
        ADD     DL, 3                   ; LCR (+3)
        OUT     DX, AL

        MOV     AL, CH
        MOV     DL, BL                  ; DLL (+0)
        OUT     DX, AL

        XOR     AL, AL
        INC     DX                      ; DLM (+1)
        PUSH    DX
        OUT     DX, AL

        MOV     AL, 47h
        INC     DX                      ; FCR (+2)
        OUT     DX, AL

        MOV     AL, 03h
        INC     DX                      ; LCR (+3)
        OUT     DX, AL

        MOV     AL, 0Bh
        INC     DX                      ; MCR (+4)
        OUT     DX, AL

        INC     DX                      ; LSR (+5)
        MOV     BH, DL

        POP     DX                      ; IER (+1)
        XOR     AL, AL
        OUT     DX, AL

        ; Fast check: if LSR == 0xFF, port is floating / non-existent -> abort immediately
        MOV     DL, BH
        IN      AL, DX
        CMP     AL, 0FFh
        JE      SS_Error

        ; Send 6-byte command + 2-byte Fletcher-16 checksum
        PUSH    ES
        PUSH    SI

        MOV     SI, BP
        PUSH    SS
        POP     ES

        MOV     DI, 0FFFFh
        MOV     BP, DI

        MOV     CX, 4

        CLI

        CALL    SS_WriteEntry

        POP     DI
        POP     ES

        POP     AX
        PUSH    AX

SS_NextSector:
        MOV     SI, 0FFFFh
        MOV     BP, SI

        MOV     CX, 0101h

        SAHF                            ; Bit 0 of AH (bCommand) -> CF (1=Write, 0=Read)
        JNC     SHORT SS_ReadEntry

        XCHG    SI, DI
        CALL    SS_WriteEntry

        INC     CX                      ; CX = 1 word (2-byte checksum echo)
        JMP     SHORT SS_ReadEntry

SS_ReadTimeout:
        PUSH    AX
        MOV     AH, 1
        CALL    SS_WaitAndPoll_Read
        POP     AX
        TEST    DL, 1
        JZ      SHORT SS_ReadByte1Ready
        JMP     SHORT SS_ReadByte2Ready

SS_ReadLoop:
        STOSW
        ADD     BP, AX
        ADC     BP, 0
        ADD     SI, BP
        ADC     SI, 0

SS_ReadEntry:
        MOV     DL, BH
        IN      AL, DX
        SHR     AL, 1
        MOV     DL, BL
        JNC     SHORT SS_ReadTimeout

SS_ReadByte1Ready:
        IN      AL, DX
        MOV     AH, AL
        MOV     DL, BH
        IN      AL, DX
        SHR     AL, 1
        JNC     SHORT SS_ReadTimeout

SS_ReadByte2Ready:
        MOV     DL, BL
        IN      AL, DX
        XCHG    AL, AH
        LOOP    SS_ReadLoop
        STI

        ; Compare Fletcher-16 checksum
        XCHG    AX, BP
        XOR     AH, AL
        MOV     CX, SI
        XOR     CL, CH
        MOV     AL, CL
        CMP     AX, BP
        JNE     SHORT SS_Error

        POP     AX
        DEC     AL
        PUSH    AX
        JZ      SHORT SS_Success

        CLI
        OUT     DX, AL                  ; Send inter-sector ACK byte
        JMP     SHORT SS_NextSector

SS_Success:
        MOV     SP, [ErrReturnSP]
        STI
        POP     BP
        POP     DI
        POP     SI
        CLC
        RET

SS_Error:
        MOV     SP, [ErrReturnSP]
        MOV     CX, 16
SS_ClearBuffer:
        MOV     DL, BH
        IN      AL, DX
        CMP     AL, 0FFh
        JE      SHORT SS_ClearComplete
        MOV     DL, BL
        TEST    AL, 8Fh
        JZ      SHORT SS_ClearComplete
        TEST    AL, 1
        IN      AL, DX
        LOOP    SS_ClearBuffer

SS_ClearComplete:
        STI
        POP     BP
        POP     DI
        POP     SI
        STC
        RET

; ----------------------------------------------------------------------------
; SS_WriteProtocol (MASM 5.10 clean)
; ----------------------------------------------------------------------------
SS_WriteLoop:
        MOV     AX, ES:[SI]
        ADD     SI, 2
        OUT     DX, AL

        ADD     BP, AX
        ADC     BP, 0
        ADD     DI, BP
        ADC     DI, 0

        MOV     DL, BH
        IN      AL, DX
        TEST    AL, 20h
        JZ      SHORT SS_WriteTimeout2

SS_WriteByte2Ready:
        MOV     DL, BL
        MOV     AL, AH
        OUT     DX, AL

SS_WriteEntry:
        MOV     DL, BH
        IN      AL, DX
        TEST    AL, 20h
        MOV     DL, BL
        JZ      SHORT SS_WriteTimeout1

SS_WriteByte1Ready:
        LOOP    SS_WriteLoop

        MOV     AX, DI
        XOR     AL, AH
        OUT     DX, AL

        CALL    SS_WaitAndPoll_Write

        MOV     AX, BP
        XOR     AL, AH
        OUT     DX, AL

        XCHG    SI, DI
        RET

SS_WriteTimeout2:
        PUSH    AX
        CALL    SS_WaitAndPoll_Write
        POP     AX
        JMP     SHORT SS_WriteByte2Ready

SS_WriteTimeout1:
        MOV     AX, OFFSET SS_WriteByte1Ready
        PUSH    AX

SS_WaitAndPoll_Write:
        MOV     AH, 20h

SS_WaitAndPoll_Read:
        PUSH    ECX
        PUSH    DX

        MOV     ECX, CS:[PollMaxLoops]
SS_PollLoop:
        MOV     DL, BH
        IN      AL, DX
        TEST    AL, AH
        JNZ     SHORT SS_PollDone
        DEC     ECX
        JNZ     SHORT SS_PollLoop

        JMP     SS_Error

SS_PollDone:
        POP     DX
        POP     ECX
        RET

SerialServer_SendReceive ENDP

; ============================================================================
; Built-In Hotkey Handlers: Ctrl+Alt+R (Refresh) & Ctrl+Alt+I (VGA Info Bar)
; ============================================================================
Int09_HotkeyHook PROC   FAR
        PUSH    AX
        PUSH    DS

        XOR     AX, AX
        MOV     DS, AX
        MOV     AL, DS:[0417h]          ; BIOS Keyboard Shift Flags
        AND     AL, 0Ch                 ; Ctrl (04h) + Alt (08h)
        CMP     AL, 0Ch
        JNE     I09_Chain

        IN      AL, 60h                 ; Read keyboard scancode
        CMP     AL, 13h                 ; 'R' make scancode
        JE      I09_SetRefresh
        CMP     AL, 17h                 ; 'I' make scancode
        JE      I09_SetInfo
        JMP     SHORT I09_Chain

I09_SetRefresh:
        MOV     BYTE PTR CS:[PendingHotkey], 1
        JMP     SHORT I09_Chain

I09_SetInfo:
        MOV     BYTE PTR CS:[PendingHotkey], 2

I09_Chain:
        POP     DS
        POP     AX
        JMP     DWORD PTR CS:[OldInt09]
Int09_HotkeyHook ENDP

; ----------------------------------------------------------------------------
; INT 28h (DOS Idle) & INT 1Ch (Timer Tick) Safe Deferred Execution
; ----------------------------------------------------------------------------
Int28_IdleHook  PROC    FAR
        CMP     BYTE PTR CS:[PendingHotkey], 0
        JE      I28_Chain
        CMP     BYTE PTR CS:[HotkeyBusy], 0
        JNE     I28_Chain
        CALL    ExecuteDeferredHotkey
I28_Chain:
        JMP     DWORD PTR CS:[OldInt28]
Int28_IdleHook  ENDP

Int1C_TimerHook PROC    FAR
        CMP     BYTE PTR CS:[PendingHotkey], 0
        JE      I1C_Chain
        CMP     BYTE PTR CS:[HotkeyBusy], 0
        JNE     I1C_Chain

        ; Only run from INT 1Ch when DOS InDOS flag == 0
        PUSH    DS
        PUSH    BX
        LDS     BX, CS:[InDosPtr]
        CMP     BYTE PTR [BX], 0
        POP     BX
        POP     DS
        JNE     I1C_Chain

        CALL    ExecuteDeferredHotkey
I1C_Chain:
        JMP     DWORD PTR CS:[OldInt1C]
Int1C_TimerHook ENDP

ExecuteDeferredHotkey PROC NEAR
        MOV     BYTE PTR CS:[HotkeyBusy], 1

        CLI
        MOV     CS:[HkSavedSS], SS
        MOV     CS:[HkSavedSP], SP
        PUSH    CS
        POP     SS
        MOV     SP, OFFSET HkStackTop
        STI

        PUSHA
        PUSH    DS
        PUSH    ES

        PUSH    CS
        POP     DS
        CLD

        MOV     AL, [PendingHotkey]
        MOV     BYTE PTR [PendingHotkey], 0
        CMP     AL, 1
        JE      EDH_DoRefresh
        CMP     AL, 2
        JE      EDH_DoInfo
        JMP     SHORT EDH_Done

EDH_DoRefresh:
        CALL    HotkeyRefreshDrives
        JMP     SHORT EDH_Done

EDH_DoInfo:
        CALL    HotkeyShowInfoBar

EDH_Done:
        POP     ES
        POP     DS
        POPA

        CLI
        MOV     SS, CS:[HkSavedSS]
        MOV     SP, CS:[HkSavedSP]
        STI

        MOV     BYTE PTR CS:[HotkeyBusy], 0
        RET
ExecuteDeferredHotkey ENDP

; ----------------------------------------------------------------------------
; Hotkey 1 (Ctrl+Alt+R): Marks UnitDirty & invalidates all COMDRV DPBs
; ----------------------------------------------------------------------------
HotkeyRefreshDrives PROC NEAR
        MOV     BYTE PTR [UnitDirty], 1
        MOV     BYTE PTR [UnitDirty+1], 1

        MOV     AH, 52h                 ; Get DOS List of Lists -> ES:BX (never re-enters driver)
        INT     21h
        LES     SI, DWORD PTR ES:[BX+00h]
        MOV     CX, 32
HRD_Walk:
        CMP     SI, 0FFFFh
        JE      HRD_Done
        MOV     AX, ES:[SI+15h]
        MOV     DX, CS
        CMP     AX, DX
        JNE     HRD_Next
        MOV     BYTE PTR ES:[SI+17h], 0FFh ; Force MediaCheck + BuildBPB on next access
HRD_Next:
        LES     SI, DWORD PTR ES:[SI+19h]
        LOOP    HRD_Walk

HRD_Done:
        PUSH    CS
        POP     ES
        MOV     DI, OFFSET OsdBar
        MOV     CX, 80
        MOV     AL, ' '
        REP     STOSB

        MOV     SI, OFFSET OsdRefreshStr
        MOV     DI, OFFSET OsdBar + 1
        MOV     CX, 66
        REP     MOVSB

        CALL    BlitOsdBarToVga
        RET
HotkeyRefreshDrives ENDP

; ----------------------------------------------------------------------------
; Hotkey 2 (Ctrl+Alt+I): Probes U0 & U1 with fast timeout & renders VGA bar
; ----------------------------------------------------------------------------
HotkeyShowInfoBar PROC  NEAR
        PUSH    CS
        POP     ES
        MOV     DI, OFFSET OsdBar
        MOV     CX, 80
        MOV     AL, ' '
        REP     STOSB

        ; Temporarily use fast timeout so unmounted unit doesn't stall
        MOV     DWORD PTR [PollMaxLoops], 120000

        ; Format "[COMDRV XXXX]"
        MOV     BYTE PTR [OsdBar + 1], '['
        MOV     DWORD PTR [OsdBar + 2], 'DMOC'
        MOV     WORD PTR [OsdBar + 6], 'VR'
        MOV     AX, [ComBase]
        MOV     DI, OFFSET OsdBar + 9
        CALL    FormatHex16Word
        MOV     BYTE PTR [OsdBar + 13], ']'

        ; Probe Unit 0 -> OsdBar + 15
        MOV     BYTE PTR [ActiveHwUnit], 0
        MOV     DI, OFFSET OsdBar + 15
        MOV     BYTE PTR [DI], 'U'
        MOV     BYTE PTR [DI+1], '0'
        MOV     BYTE PTR [DI+2], ':'
        ADD     DI, 3
        CALL    FormatUnitModelToOsd

        ; Probe Unit 1 -> OsdBar + 47
        MOV     BYTE PTR [ActiveHwUnit], 1
        MOV     DI, OFFSET OsdBar + 47
        MOV     BYTE PTR [DI], 'U'
        MOV     BYTE PTR [DI+1], '1'
        MOV     BYTE PTR [DI+2], ':'
        ADD     DI, 3
        CALL    FormatUnitModelToOsd

        ; Restore runtime SD card timeout
        MOV     DWORD PTR [PollMaxLoops], 350000

        CALL    BlitOsdBarToVga
        RET
HotkeyShowInfoBar ENDP

FormatUnitModelToOsd PROC NEAR
        PUSH    DI
        CALL    ProbeRemoteUnit
        POP     DI
        JC      FUMO_NotMounted

        ; Copy up to 26 chars of byte-swapped ATA Model String (SectorBuf + 54)
        MOV     SI, OFFSET SectorBuf + 54
        MOV     CX, 13                  ; 13 words = 26 chars
FUMO_Swap:
        MOV     AX, [SI]
        XCHG    AL, AH
        MOV     [DI], AX
        ADD     SI, 2
        ADD     DI, 2
        LOOP    FUMO_Swap
        RET

FUMO_NotMounted:
        MOV     SI, OFFSET OsdNoMountStr
        MOV     CX, 11
        REP     MOVSB
        RET
FormatUnitModelToOsd ENDP

FormatHex16Word PROC    NEAR
        MOV     CX, 4
FH16W_Loop:
        ROL     AX, 4
        MOV     DL, AL
        AND     DL, 0Fh
        ADD     DL, '0'
        CMP     DL, '9'
        JBE     FH16W_Put
        ADD     DL, 7
FH16W_Put:
        MOV     [DI], DL
        INC     DI
        LOOP    FH16W_Loop
        RET
FormatHex16Word ENDP

BlitOsdBarToVga PROC    NEAR
        PUSH    ES
        MOV     AX, 0B800h
        MOV     ES, AX
        XOR     DI, DI
        MOV     SI, OFFSET OsdBar
        MOV     CX, 80
BOB_Loop:
        LODSB
        MOV     AH, 1Fh                 ; Bright White on Blue status bar
        STOSW
        LOOP    BOB_Loop
        POP     ES
        RET
BlitOsdBarToVga ENDP

; ============================================================================
; One-Shot INT 21h Hook & RelocateSingleUnit
; ============================================================================
Int21_RelocHook PROC    FAR
        CMP     AH, 1Ah
        JE      RH_Trigger
        JMP     DWORD PTR CS:[OldInt21]

RH_Trigger:
        PUSHF
        PUSHA
        PUSH    DS
        PUSH    ES

        PUSH    CS
        POP     DS

        CLI
        XOR     AX, AX
        MOV     ES, AX
        MOV     AX, WORD PTR [OldInt21]
        MOV     ES:[21h*4], AX
        MOV     AX, WORD PTR [OldInt21+2]
        MOV     ES:[21h*4+2], AX
        STI

        MOV     BL, 0
        CALL    RelocateSingleUnit

        MOV     BL, 1
        CALL    RelocateSingleUnit

        POP     ES
        POP     DS
        POPA
        POPF
        JMP     DWORD PTR CS:[OldInt21]
Int21_RelocHook ENDP

RelocateSingleUnit PROC NEAR
        PUSH    CS
        POP     DS
        XOR     BH, BH
        CMP     BYTE PTR [UnitPresent + BX], 0
        JE      RSU_Exit

        MOV     AL, [UnitTargetDrv + BX]
        CMP     AL, 0FFh
        JE      RSU_Exit
        CMP     AL, [UnitOrigDrv + BX]
        JE      RSU_Exit

        PUSH    BX

        MOV     AH, 52h
        INT     21h
        POP     DI

        MOV     AL, [UnitTargetDrv + DI]
        CMP     AL, ES:[BX+21h]
        JAE     RSU_Exit

        MOV     AH, AL
        INC     AH
        CMP     ES:[BX+20h], AH
        JAE     RSU_NblkOk
        MOV     ES:[BX+20h], AH
RSU_NblkOk:
        LDS     SI, DWORD PTR ES:[BX+00h]
        MOV     CX, 32
RSU_FindDpb:
        CMP     SI, 0FFFFh
        JE      RSU_RestoreDsExit
        MOV     AX, [SI+15h]
        MOV     DX, CS
        CMP     AX, DX
        JNE     RSU_NextDpb
        MOV     AX, DI
        CMP     BYTE PTR [SI+01h], AL
        JE      RSU_FoundDpb
RSU_NextDpb:
        LDS     SI, DWORD PTR [SI+19h]
        LOOP    RSU_FindDpb
        JMP     SHORT RSU_RestoreDsExit

RSU_FoundDpb:
        MOV     AL, CS:[UnitTargetDrv + DI]
        MOV     [SI+00h], AL
        MOV     BYTE PTR [SI+17h], 0FFh

        PUSH    DS
        PUSH    SI

        LDS     SI, DWORD PTR ES:[BX+16h]

        MOVZX   AX, BYTE PTR CS:[UnitTargetDrv + DI]
        MOV     CX, 88
        MUL     CX
        MOV     BX, SI
        ADD     BX, AX

        MOVZX   AX, BYTE PTR CS:[UnitOrigDrv + DI]
        MUL     CX
        ADD     SI, AX

        CMP     WORD PTR [SI+43h], 0
        JE      RSU_WriteTargetCds

        PUSH    DS
        POP     ES
        PUSH    SI
        PUSH    DI
        MOV     DI, BX
        CLD
        MOV     CX, 88
        REP     MOVSB
        POP     DI
        POP     SI

        MOV     WORD PTR [SI+43h], 0

RSU_WriteTargetCds:
        POP     AX
        POP     DX
        MOV     WORD PTR [BX+45h], AX
        MOV     WORD PTR [BX+47h], DX

        MOV     AL, CS:[UnitTargetDrv + DI]
        ADD     AL, 'A'
        MOV     BYTE PTR [BX], AL
        MOV     BYTE PTR [BX+1], ':'
        MOV     BYTE PTR [BX+2], '\'
        MOV     BYTE PTR [BX+3], 0
        MOV     WORD PTR [BX+43h], 4000h
        MOV     WORD PTR [BX+49h], 0FFFFh
        MOV     WORD PTR [BX+4Fh], 2

RSU_RestoreDsExit:
        PUSH    CS
        POP     DS
RSU_Exit:
        RET
RelocateSingleUnit ENDP

; ============================================================================
; End of Resident Code/Data
; ============================================================================
EndResident     LABEL   BYTE

; ----------------------------------------------------------------------------
; Command 0: INIT (Transient, discarded after boot)
; ----------------------------------------------------------------------------
ReqDrive0       DB      0FFh
ReqDrive1       DB      0FFh

Cmd_Init        PROC    NEAR
        CLD
        PUSH    ES
        XOR     AX, AX
        MOV     ES, AX
        MOV     AX, ES:[0400h]
        POP     ES
        OR      AX, AX
        JZ      DI_CheckArgs
        MOV     [ComBase], AX

DI_CheckArgs:
        LES     DI, [ReqHdrPtr]
        LDS     SI, DWORD PTR ES:[DI+18]

DI_SkipExe:
        LODSB
        OR      AL, AL
        JZ      DI_ArgsDone
        CMP     AL, 0Dh
        JE      DI_ArgsDone
        CMP     AL, 0Ah
        JE      DI_ArgsDone
        CMP     AL, ' '
        JE      DI_FindSwitch
        CMP     AL, 09h
        JE      DI_FindSwitch
        JMP     DI_SkipExe

DI_FindSwitch:
        LODSB
        OR      AL, AL
        JZ      DI_ArgsDone
        CMP     AL, 0Dh
        JE      DI_ArgsDone
        CMP     AL, 0Ah
        JE      DI_ArgsDone
        CMP     AL, '/'
        JNE     DI_FindSwitch

        LODSB
        OR      AL, AL
        JZ      DI_ArgsDone
        CMP     AL, 0Dh
        JE      DI_ArgsDone
        AND     AL, 0DFh

        CMP     AL, 'L'
        JNE     DI_ChkBaudSw
        MOV     AL, [SI]
        CMP     AL, ':'
        JE      DI_ParseL0
        CMP     AL, '0'
        JE      DI_ParseL0Digit
        CMP     AL, '1'
        JE      DI_ParseL1Digit
        JMP     DI_FindSwitch

DI_ParseL0Digit:
        INC     SI
        CMP     BYTE PTR [SI], ':'
        JNE     DI_FindSwitch
DI_ParseL0:
        INC     SI
        LODSB
        AND     AL, 0DFh
        SUB     AL, 'A'
        CMP     AL, 25
        JA      DI_FindSwitch
        MOV     CS:[ReqDrive0], AL
        JMP     DI_FindSwitch

DI_ParseL1Digit:
        INC     SI
        CMP     BYTE PTR [SI], ':'
        JNE     DI_FindSwitch
        INC     SI
        LODSB
        AND     AL, 0DFh
        SUB     AL, 'A'
        CMP     AL, 25
        JA      DI_FindSwitch
        MOV     CS:[ReqDrive1], AL
        JMP     DI_FindSwitch

DI_ChkBaudSw:
        CMP     AL, 'B'
        JNE     DI_ChkPortSw
        CMP     BYTE PTR [SI], ':'
        JNE     DI_FindSwitch
        INC     SI
        CALL    ParseDec32
        CMP     EAX, 9600
        JE      DI_Baud9600
        CMP     EAX, 28800
        JE      DI_Baud28800
        CMP     EAX, 57600
        JE      DI_Baud57600
        CMP     EAX, 115200
        JE      DI_Baud115200
        JMP     DI_FindSwitch
DI_Baud9600:
        MOV     WORD PTR CS:[BaudDiv], 12
        JMP     DI_FindSwitch
DI_Baud28800:
        MOV     WORD PTR CS:[BaudDiv], 4
        JMP     DI_FindSwitch
DI_Baud57600:
        MOV     WORD PTR CS:[BaudDiv], 2
        JMP     DI_FindSwitch
DI_Baud115200:
        MOV     WORD PTR CS:[BaudDiv], 1
        JMP     DI_FindSwitch

DI_ChkPortSw:
        CMP     AL, 'P'
        JNE     DI_FindSwitch
        CMP     BYTE PTR [SI], ':'
        JNE     DI_FindSwitch
        INC     SI

        MOV     AL, [SI]
        AND     AL, 0DFh
        CMP     AL, 'C'
        JNE     DI_HexPort
        MOV     AL, [SI+3]
        SUB     AL, '1'
        CMP     AL, 3
        JA      DI_FindSwitch
        MOVZX   BX, AL
        SHL     BX, 1
        XOR     AX, AX
        MOV     ES, AX
        MOV     AX, ES:[0400h+BX]
        OR      AX, AX
        JZ      DI_FindSwitch
        MOV     CS:[ComBase], AX
        ADD     SI, 4
        JMP     DI_FindSwitch

DI_HexPort:
        XOR     DX, DX
        MOV     CX, 4
DI_HexLoop:
        LODSB
        CMP     AL, '0'
        JB      DI_HexSave
        CMP     AL, '9'
        JBE     DI_HexDig
        AND     AL, 0DFh
        CMP     AL, 'A'
        JB      DI_HexSave
        CMP     AL, 'F'
        JA      DI_HexSave
        SUB     AL, 'A' - 10
        JMP     DI_HexShl
DI_HexDig:
        SUB     AL, '0'
DI_HexShl:
        SHL     DX, 4
        OR      DL, AL
        LOOP    DI_HexLoop
DI_HexSave:
        OR      DX, DX
        JZ      DI_FindSwitch
        MOV     CS:[ComBase], DX
        JMP     DI_FindSwitch

DI_ArgsDone:
        PUSH    CS
        POP     DS

        ; Guard against duplicate drive letters (e.g., /L0:S /L1:S)
        MOV     AL, [ReqDrive0]
        CMP     AL, 0FFh
        JE      DI_DupChkDone
        CMP     AL, [ReqDrive1]
        JNE     DI_DupChkDone
        MOV     BYTE PTR [ReqDrive1], 0FFh
        MOV     DX, OFFSET MsgDupDrv
        MOV     AH, 09h
        INT     21h
DI_DupChkDone:

        ; Mask IRQ3 & IRQ4 on 8259 PIC
        IN      AL, 21h
        OR      AL, 18h
        OUT     21h, AL

        LES     DI, [ReqHdrPtr]
        MOV     AL, ES:[DI+22]
        MOV     [FirstOrigDrive], AL

        XOR     BP, BP

        CMP     BYTE PTR [ReqDrive0], 0FFh
        JNE     DI_MountU0
        CMP     BYTE PTR [ReqDrive1], 0FFh
        JNE     DI_CheckU1
DI_MountU0:
        MOV     BYTE PTR [ActiveHwUnit], 0
        MOV     BX, BP
        PUSH    BP
        CALL    FetchRemoteBpbForLogUnit
        POP     BP
        JC      DI_U0KeepDirty
        MOV     BX, BP
        MOV     BYTE PTR [UnitDirty + BX], 0
DI_U0KeepDirty:
        MOV     BX, BP
        MOV     BYTE PTR [LogToHwUnit + BX], 0
        MOV     BYTE PTR [UnitPresent + BX], 1
        MOV     AL, [ReqDrive0]
        MOV     [UnitTargetDrv + BX], AL
        MOV     AL, [FirstOrigDrive]
        MOV     CX, BX
        ADD     AL, CL
        MOV     [UnitOrigDrv + BX], AL
        INC     BP

DI_CheckU1:
        CMP     BYTE PTR [ReqDrive1], 0FFh
        JNE     DI_MountU1
        CMP     BYTE PTR [ReqDrive0], 0FFh
        JNE     DI_FinishInit
DI_MountU1:
        MOV     BYTE PTR [ActiveHwUnit], 1
        MOV     BX, BP
        PUSH    BP
        CALL    FetchRemoteBpbForLogUnit
        POP     BP
        JC      DI_U1KeepDirty
        MOV     BX, BP
        MOV     BYTE PTR [UnitDirty + BX], 0
DI_U1KeepDirty:
        MOV     BX, BP
        MOV     BYTE PTR [LogToHwUnit + BX], 1
        MOV     BYTE PTR [UnitPresent + BX], 1
        MOV     AL, [ReqDrive1]
        MOV     [UnitTargetDrv + BX], AL
        MOV     AL, [FirstOrigDrive]
        MOV     CX, BX
        ADD     AL, CL
        MOV     [UnitOrigDrv + BX], AL
        INC     BP

DI_FinishInit:
        MOV     AX, BP
        MOV     [NumUnits], AL

        PUSH    BP
        MOV     DX, OFFSET BootMsg
        MOV     AH, 09h
        INT     21h
        POP     BP

        XOR     SI, SI
        XOR     BH, BH
DI_PrintUnitLoop:
        MOV     AX, SI
        CMP     AL, [NumUnits]
        JAE     DI_InstallHooks

        MOV     AL, [LogToHwUnit + SI]
        ADD     AL, '0'
        MOV     [MsgUnitDigit], AL

        MOV     AL, [UnitTargetDrv + SI]
        CMP     AL, 0FFh
        JE      DI_UseSeqDrv
        CMP     AL, [UnitOrigDrv + SI]
        JE      DI_UseSeqDrv
        MOV     BH, 1
        JMP     SHORT DI_ShowUnitDrv
DI_UseSeqDrv:
        MOV     AL, [UnitOrigDrv + SI]
DI_ShowUnitDrv:
        ADD     AL, 'A'
        MOV     [DrvLetterMsg], AL
        PUSH    SI
        PUSH    BX
        MOV     DX, OFFSET MsgAssignedDrv
        MOV     AH, 09h
        INT     21h
        POP     BX
        POP     SI

        INC     SI
        JMP     SHORT DI_PrintUnitLoop

DI_InstallHooks:
        ; Get DOS InDOS Flag pointer (INT 21h / AH=34h -> ES:BX)
        PUSH    BX
        MOV     AH, 34h
        INT     21h
        MOV     WORD PTR [InDosPtr], BX
        MOV     WORD PTR [InDosPtr+2], ES
        POP     BX

        CLI
        XOR     AX, AX
        MOV     ES, AX

        ; Hook INT 09h (Keyboard)
        MOV     AX, ES:[09h*4]
        MOV     WORD PTR [OldInt09], AX
        MOV     AX, ES:[09h*4+2]
        MOV     WORD PTR [OldInt09+2], AX
        MOV     WORD PTR ES:[09h*4], OFFSET Int09_HotkeyHook
        MOV     ES:[09h*4+2], CS

        ; Hook INT 1Ch (Timer Tick)
        MOV     AX, ES:[1Ch*4]
        MOV     WORD PTR [OldInt1C], AX
        MOV     AX, ES:[1Ch*4+2]
        MOV     WORD PTR [OldInt1C+2], AX
        MOV     WORD PTR ES:[1Ch*4], OFFSET Int1C_TimerHook
        MOV     ES:[1Ch*4+2], CS

        ; Hook INT 28h (DOS Idle)
        MOV     AX, ES:[28h*4]
        MOV     WORD PTR [OldInt28], AX
        MOV     AX, ES:[28h*4+2]
        MOV     WORD PTR [OldInt28+2], AX
        MOV     WORD PTR ES:[28h*4], OFFSET Int28_IdleHook
        MOV     ES:[28h*4+2], CS

        ; Hook INT 21h if drive letter relocation is needed
        OR      BH, BH
        JZ      DI_HooksDone
        MOV     AX, ES:[21h*4]
        MOV     WORD PTR [OldInt21], AX
        MOV     AX, ES:[21h*4+2]
        MOV     WORD PTR [OldInt21+2], AX
        MOV     WORD PTR ES:[21h*4], OFFSET Int21_RelocHook
        MOV     ES:[21h*4+2], CS

DI_HooksDone:
        STI
        MOV     DWORD PTR [PollMaxLoops], 350000 ; ~1.5s runtime SD card timeout

        LES     DI, [ReqHdrPtr]
        MOV     AL, [NumUnits]
        MOV     ES:[DI+13], AL
        MOV     WORD PTR ES:[DI+14], OFFSET EndResident
        MOV     WORD PTR ES:[DI+16], CS
        MOV     WORD PTR ES:[DI+18], OFFSET BPB_PtrArray
        MOV     WORD PTR ES:[DI+20], CS
        MOV     WORD PTR ES:[DI+3], 0100h
        RET
Cmd_Init        ENDP

ParseDec32      PROC    NEAR
        XOR     EAX, EAX
        XOR     EBX, EBX
PD32_Loop:
        MOV     BL, [SI]
        CMP     BL, '0'
        JB      PD32_Done
        CMP     BL, '9'
        JA      PD32_Done
        INC     SI
        SUB     BL, '0'
        IMUL    EAX, 10
        ADD     EAX, EBX
        JMP     SHORT PD32_Loop
PD32_Done:
        RET
ParseDec32      ENDP

BootMsg         DB      'COMDRV: XTIDE-SD Dual-Unit Driver v4.9 installed (Ctrl+Alt+R/I).', 0Dh, 0Ah, '$'
MsgDupDrv       DB      'COMDRV: Warning - duplicate drive letter ignored for U1, using auto.', 0Dh, 0Ah, '$'
MsgAssignedDrv  DB      '  Unit U'
MsgUnitDigit    DB      '0 assigned DOS drive: '
DrvLetterMsg    DB      '?:', 0Dh, 0Ah, '$'

CODE    ENDS
        END

