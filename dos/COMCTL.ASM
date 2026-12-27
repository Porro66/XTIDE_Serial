; ============================================================================
;  COMCTL.ASM - Control & Diagnostic Utility for COMDRV.SYS (v2.x Dual-Unit)
;  Build: MASM COMCTL.ASM; -> LINK COMCTL.OBJ; -> EXE2BIN COMCTL.EXE COMCTL.COM
;  Usage: COMCTL [/P:COM1..4] [/B:9600..115200] [INFO | DIAG [0|1] | BENCH [0|1] | REFRESH]
; ============================================================================

        .386

CODE    SEGMENT USE16 PUBLIC 'CODE'
        ASSUME  CS:CODE, DS:CODE, ES:CODE

        ORG     0100h

Start:
        JMP     Main

; ----------------------------------------------------------------------------
; Configuration & State Variables
; ----------------------------------------------------------------------------
DrvSeg          DW      0               ; Resident COMDRV.SYS segment (0 = not found)
ComBase         DW      03F8h           ; Default COM1
BaudDiv         DW      12              ; Default 9600 bps (115200 / 9600 = 12)
TargetUnit      DB      00h             ; 0 = Master (U0), 1 = Slave (U1)
SubCmd          DB      00h             ; 0=INFO, 1=DIAG, 2=BENCH, 3=REFRESH

PktBuf          DB      8 DUP (0)
SectorBuf       DB      512 DUP (0)
ModelStr        DB      42 DUP (0)

; ----------------------------------------------------------------------------
; Messages
; ----------------------------------------------------------------------------
BannerMsg       DB      'COMCTL v2.0 - XTIDE-SD Serial Drive Control Utility', 0Dh, 0Ah, '$'
DrvFoundMsg     DB      'Driver : COMDRV.SYS v2.x resident (Port 0x'
DrvPortHex      DB      '03F8, '
DrvBaudStr      DB      '115200 bps)', 0Dh, 0Ah, '$'
DrvMapMsg       DB      'Mapped : '
DrvMapList      DB      24 DUP (' ')
DrvNotFoundMsg  DB      'Driver : Not resident (standalone mode, Port 0x'
StdPortHex      DB      '03F8, '
StdBaudStr      DB      '115200 bps)', 0Dh, 0Ah, '$'

UnitHdr0        DB      'Unit 0 (Master): $'
UnitHdr1        DB      'Unit 1 (Slave) : $'
NoRespMsg       DB      'No response / Not mounted', 0Dh, 0Ah, '$'
DiagOkMsg       DB      'DIAG OK - Fletcher-16 handshake verified.', 0Dh, 0Ah, '$'
DiagFailMsg     DB      'DIAG FAILED - Timeout or checksum error.', 0Dh, 0Ah, '$'
BenchStartMsg   DB      'Benchmarking 8 KB (16 sectors) read on Unit '
BenchUnitDig    DB      '0...', 0Dh, 0Ah, '$'
BenchResMsg     DB      'Result : '
BenchKbStr      DB      '    0 KB/s (16 sectors in '
BenchTickStr    DB      '   0 ticks)', 0Dh, 0Ah, '$'
RefreshOkMsg    DB      'DOS disk buffers flushed and COMDRV DPBs invalidated.', 0Dh, 0Ah, '$'
RefreshNoDrvMsg DB      'COMDRV.SYS is not loaded in memory.', 0Dh, 0Ah, '$'
HelpMsg         DB      'Usage: COMCTL [/P:COM1..4] [/B:9600|28800|57600|115200]', 0Dh, 0Ah
                DB      '              [INFO | DIAG [0|1] | BENCH [0|1] | REFRESH]', 0Dh, 0Ah, '$'

; ============================================================================
; Main Entry Point
; ============================================================================
Main:
        CLD
        PUSH    CS
        POP     DS
        PUSH    CS
        POP     ES

        ; Default ComBase from BIOS Data Area COM1 (0040:0000)
        PUSH    ES
        XOR     AX, AX
        MOV     ES, AX
        MOV     AX, ES:[0400h]
        POP     ES
        OR      AX, AX
        JZ      M_FindDrv
        MOV     [ComBase], AX

M_FindDrv:
        CALL    FindResidentDriver
        CALL    ParseCmdLine

        MOV     DX, OFFSET BannerMsg
        MOV     AH, 09h
        INT     21h

        CMP     WORD PTR [DrvSeg], 0
        JE      M_ShowStandalone

        MOV     AX, [ComBase]
        MOV     DI, OFFSET DrvPortHex
        CALL    FormatHex16
        MOV     DI, OFFSET DrvBaudStr
        CALL    FormatBaudStr
        MOV     DX, OFFSET DrvFoundMsg
        MOV     AH, 09h
        INT     21h

        CALL    ShowMappedDrives
        JMP     SHORT M_Dispatch

M_ShowStandalone:
        MOV     AX, [ComBase]
        MOV     DI, OFFSET StdPortHex
        CALL    FormatHex16
        MOV     DI, OFFSET StdBaudStr
        CALL    FormatBaudStr
        MOV     DX, OFFSET DrvNotFoundMsg
        MOV     AH, 09h
        INT     21h

M_Dispatch:
        CALL    InitUart

        MOV     AL, [SubCmd]
        CMP     AL, 1
        JE      Do_Diag
        CMP     AL, 2
        JE      Do_Bench
        CMP     AL, 3
        JE      Do_Refresh

        ; Default (0): INFO (probes both Master U0 and Slave U1)
        MOV     BYTE PTR [TargetUnit], 0
        MOV     DX, OFFSET UnitHdr0
        MOV     AH, 09h
        INT     21h
        CALL    PrintUnitInfo

        MOV     BYTE PTR [TargetUnit], 1
        MOV     DX, OFFSET UnitHdr1
        MOV     AH, 09h
        INT     21h
        CALL    PrintUnitInfo
        JMP     M_ExitOk

Do_Diag:
        CALL    ProbeUnit
        JC      D_DiagFail
        MOV     DX, OFFSET DiagOkMsg
        MOV     AH, 09h
        INT     21h
        JMP     M_ExitOk
D_DiagFail:
        MOV     DX, OFFSET DiagFailMsg
        MOV     AH, 09h
        INT     21h
        MOV     AX, 4C01h
        INT     21h

Do_Bench:
        CALL    RunBenchmark
        JMP     M_ExitOk

Do_Refresh:
        CALL    RefreshDosDrives
        JMP     M_ExitOk

M_ExitOk:
        MOV     AX, 4C00h
        INT     21h

; ============================================================================
; FindResidentDriver: Walks DOS Device Chain for 'COMDRV' (v1.x or v2.x)
; Resident offsets: ComBase=001Eh, BaudDiv=0020h
; ============================================================================
FindResidentDriver PROC NEAR
        PUSH    ES
        MOV     AH, 52h                 ; DOS Get List of Lists -> ES:BX
        INT     21h
        ADD     BX, 22h                 ; ES:BX -> NUL device header (head of chain)

FRD_Loop:
        CMP     BX, 0FFFFh
        JE      FRD_NotFound
        CMP     DWORD PTR ES:[BX+12h], 'DMOC'
        JNE     FRD_Next
        CMP     WORD PTR ES:[BX+16h], 'VR'
        JNE     FRD_Next

        MOV     [DrvSeg], ES
        MOV     AX, ES:[BX+1Eh]         ; Inherit resident ComBase
        MOV     [ComBase], AX
        MOV     AX, ES:[BX+20h]         ; Inherit resident BaudDiv
        MOV     [BaudDiv], AX
        POP     ES
        RET

FRD_Next:
        LES     BX, DWORD PTR ES:[BX]
        JMP     SHORT FRD_Loop

FRD_NotFound:
        MOV     WORD PTR [DrvSeg], 0
        POP     ES
        RET
FindResidentDriver ENDP

; ============================================================================
; ShowMappedDrives: Lists all DOS drive letters currently bound to DrvSeg
; ============================================================================
ShowMappedDrives PROC NEAR
        PUSH    ES
        PUSH    SI
        PUSH    DI

        MOV     DI, OFFSET DrvMapList
        MOV     CX, 21
        MOV     AL, ' '
        REP     STOSB
        MOV     DI, OFFSET DrvMapList

        MOV     AH, 52h
        INT     21h
        LES     SI, DWORD PTR ES:[BX+00h] ; ES:SI -> First DPB
        MOV     CX, 32
SMD_Walk:
        CMP     SI, 0FFFFh
        JE      SMD_Done
        MOV     AX, ES:[SI+15h]         ; Device Header Segment
        CMP     AX, [DrvSeg]
        JNE     SMD_Next

        MOV     AL, ES:[SI+00h]         ; Drive number (0=A..25=Z)
        ADD     AL, 'A'
        MOV     [DI], AL
        MOV     BYTE PTR [DI+1], ':'
        MOV     BYTE PTR [DI+2], ' '
        MOV     BYTE PTR [DI+3], '('
        MOV     BYTE PTR [DI+4], 'U'
        MOV     AL, ES:[SI+01h]         ; Sub-unit (0 or 1)
        ADD     AL, '0'
        MOV     [DI+5], AL
        MOV     BYTE PTR [DI+6], ')'
        MOV     BYTE PTR [DI+7], ' '
        ADD     DI, 8

SMD_Next:
        LES     SI, DWORD PTR ES:[SI+19h]
        LOOP    SMD_Walk

SMD_Done:
        MOV     BYTE PTR [DI], 0Dh
        MOV     BYTE PTR [DI+1], 0Ah
        MOV     BYTE PTR [DI+2], '$'

        MOV     DX, OFFSET DrvMapMsg
        MOV     AH, 09h
        INT     21h

        POP     DI
        POP     SI
        POP     ES
        RET
ShowMappedDrives ENDP

; ============================================================================
; RefreshDosDrives: Flushes DOS buffers (AH=0Dh) & marks all COMDRV DPBs dirty
; ============================================================================
RefreshDosDrives PROC NEAR
        CMP     WORD PTR [DrvSeg], 0
        JE      RDD_NoDrv

        MOV     AH, 0Dh                 ; Disk Reset: flush all dirty DOS buffers
        INT     21h

        PUSH    ES
        MOV     AH, 52h
        INT     21h
        LES     SI, DWORD PTR ES:[BX+00h]
        MOV     CX, 32
RDD_Walk:
        CMP     SI, 0FFFFh
        JE      RDD_Done
        MOV     AX, ES:[SI+15h]
        CMP     AX, [DrvSeg]
        JNE     RDD_Next
        MOV     BYTE PTR ES:[SI+17h], 0FFh ; Force MediaCheck + BuildBPB on next access
RDD_Next:
        LES     SI, DWORD PTR ES:[SI+19h]
        LOOP    RDD_Walk

RDD_Done:
        POP     ES
        MOV     DX, OFFSET RefreshOkMsg
        MOV     AH, 09h
        INT     21h
        RET

RDD_NoDrv:
        MOV     DX, OFFSET RefreshNoDrvMsg
        MOV     AH, 09h
        INT     21h
        RET
RefreshDosDrives ENDP

; ============================================================================
; ProbeUnit: Sends XTIDE 0xA0 INQUIRE for [TargetUnit], verifies Fletcher-16
; ============================================================================
ProbeUnit       PROC    NEAR
        CALL    DrainUartRx

        MOV     BYTE PTR [PktBuf], 0A0h
        MOV     AL, 0A0h
        CMP     BYTE PTR [TargetUnit], 0
        JE      PU_U0
        MOV     AL, 0B0h
PU_U0:
        MOV     [PktBuf + 1], AL
        MOV     BYTE PTR [PktBuf + 2], 01h
        MOV     BYTE PTR [PktBuf + 3], 01h
        MOV     BYTE PTR [PktBuf + 4], 0FEh
        MOV     BYTE PTR [PktBuf + 5], 0Ch

        MOV     SI, OFFSET PktBuf
        MOV     CX, 6
        CALL    CalcFletcher16
        MOV     WORD PTR [PktBuf + 6], AX

        MOV     SI, OFFSET PktBuf
        MOV     CX, 8
PU_TxLoop:
        LODSB
        CALL    UartSendByte
        JC      PU_Fail
        LOOP    PU_TxLoop

        MOV     DI, OFFSET SectorBuf
        CALL    RecvSectorFletcher
        JC      PU_Fail

        TEST    WORD PTR [SectorBuf + 316], 0002h
        JZ      PU_Fail

        CLC
        RET
PU_Fail:
        STC
        RET
ProbeUnit       ENDP

; ============================================================================
; PrintUnitInfo: Probes [TargetUnit] and prints ATA model string & C/H/S
; ============================================================================
PrintUnitInfo   PROC    NEAR
        CALL    ProbeUnit
        JNC     PUI_Mounted
        MOV     DX, OFFSET NoRespMsg
        MOV     AH, 09h
        INT     21h
        RET

PUI_Mounted:
        MOV     SI, OFFSET SectorBuf + 54
        MOV     DI, OFFSET ModelStr
        MOV     CX, 20
PUI_SwapLoop:
        MOV     AX, [SI]
        XCHG    AL, AH
        MOV     [DI], AX
        ADD     SI, 2
        ADD     DI, 2
        LOOP    PUI_SwapLoop

        ; Trim trailing spaces
        MOV     DI, OFFSET ModelStr + 39
        MOV     CX, 40
PUI_Trim:
        CMP     BYTE PTR [DI], ' '
        JNE     PUI_EndStr
        DEC     DI
        LOOP    PUI_Trim
PUI_EndStr:
        MOV     BYTE PTR [DI + 1], '$'
        MOV     DX, OFFSET ModelStr
        MOV     AH, 09h
        INT     21h

        ; Print " (CHS: C/H/S)"
        MOV     DL, ' '
        MOV     AH, 02h
        INT     21h
        MOV     DL, '('
        INT     21h

        MOVZX   EAX, WORD PTR [SectorBuf + 2]   ; Cylinders
        CALL    PrintDec32
        MOV     DL, '/'
        MOV     AH, 02h
        INT     21h
        MOVZX   EAX, WORD PTR [SectorBuf + 6]   ; Heads
        CALL    PrintDec32
        MOV     DL, '/'
        MOV     AH, 02h
        INT     21h
        MOVZX   EAX, WORD PTR [SectorBuf + 12]  ; Sectors/Track
        CALL    PrintDec32

        MOV     DL, ')'
        MOV     AH, 02h
        INT     21h
        MOV     DL, 0Dh
        INT     21h
        MOV     DL, 0Ah
        INT     21h
        RET
PrintUnitInfo   ENDP

; ============================================================================
; RunBenchmark: Reads 16 sectors (8 KB) from LBA 0 and computes KB/s
; ============================================================================
RunBenchmark    PROC    NEAR
        MOV     AL, [TargetUnit]
        ADD     AL, '0'
        MOV     [BenchUnitDig], AL
        MOV     DX, OFFSET BenchStartMsg
        MOV     AH, 09h
        INT     21h

        CALL    ProbeUnit
        JC      RB_Fail

        CALL    GetBiosTicks
        MOV     BP, AX                  ; Start tick

        ; Build 0xA2 Read Sector command for 16 sectors at CHS 0/0/1 (or LBA 0)
        MOV     BYTE PTR [PktBuf], 0A2h
        MOV     AL, 00h
        CMP     BYTE PTR [TargetUnit], 0
        JE      RB_U0
        MOV     AL, 10h
RB_U0:
        MOV     [PktBuf + 1], AL
        MOV     BYTE PTR [PktBuf + 2], 16
        MOV     BYTE PTR [PktBuf + 3], 1
        MOV     BYTE PTR [PktBuf + 4], 0
        MOV     BYTE PTR [PktBuf + 5], 0

        MOV     SI, OFFSET PktBuf
        MOV     CX, 6
        CALL    CalcFletcher16
        MOV     WORD PTR [PktBuf + 6], AX

        MOV     SI, OFFSET PktBuf
        MOV     CX, 8
RB_TxCmd:
        LODSB
        CALL    UartSendByte
        JC      RB_Fail
        LOOP    RB_TxCmd

        MOV     CX, 16
RB_SecLoop:
        PUSH    CX
        MOV     DI, OFFSET SectorBuf
        CALL    RecvSectorFletcher
        POP     CX
        JC      RB_Fail

        CMP     CX, 1
        JE      RB_NoAck
        MOV     AL, CL
        DEC     AL
        CALL    UartSendByte
        JC      RB_Fail
RB_NoAck:
        LOOP    RB_SecLoop

        CALL    GetBiosTicks
        SUB     AX, BP
        OR      AX, AX
        JNZ     RB_TicksOk
        MOV     AX, 1
RB_TicksOk:
        MOV     BX, AX                  ; BX = elapsed BIOS ticks
        MOV     DI, OFFSET BenchTickStr
        CALL    FormatDec16Right4

        ; KB/s = (8 KB * 182) / (ticks * 10) = 146 / ticks
        MOV     AX, 146
        XOR     DX, DX
        DIV     BX
        MOV     DI, OFFSET BenchKbStr
        CALL    FormatDec16Right4

        MOV     DX, OFFSET BenchResMsg
        MOV     AH, 09h
        INT     21h
        RET

RB_Fail:
        MOV     DX, OFFSET DiagFailMsg
        MOV     AH, 09h
        INT     21h
        RET
RunBenchmark    ENDP

; ============================================================================
; Command-Line Parser (/P:, /B:, INFO, DIAG, BENCH, REFRESH, /?)
; ============================================================================
ParseCmdLine    PROC    NEAR
        MOV     SI, 81h
PCL_Next:
        LODSB
        CMP     AL, 0Dh
        JE      PCL_Done
        OR      AL, AL
        JZ      PCL_Done
        CMP     AL, ' '
        JE      PCL_Next
        CMP     AL, 09h
        JE      PCL_Next

        CMP     AL, '/'
        JE      PCL_Switch

        AND     AL, 0DFh
        CMP     AL, 'I'
        JE      PCL_Info
        CMP     AL, 'D'
        JE      PCL_Diag
        CMP     AL, 'B'
        JE      PCL_Bench
        CMP     AL, 'R'
        JE      PCL_Refresh
        JMP     SHORT PCL_Next

PCL_Info:
        MOV     BYTE PTR [SubCmd], 0
        JMP     SHORT PCL_SkipWord
PCL_Diag:
        MOV     BYTE PTR [SubCmd], 1
        JMP     SHORT PCL_OptUnit
PCL_Bench:
        MOV     BYTE PTR [SubCmd], 2
        JMP     SHORT PCL_OptUnit
PCL_Refresh:
        MOV     BYTE PTR [SubCmd], 3
        JMP     SHORT PCL_SkipWord

PCL_OptUnit:
        LODSB
        CMP     AL, 0Dh
        JE      PCL_Done
        CMP     AL, ' '
        JE      PCL_ChkUnitDig
        CMP     AL, 09h
        JE      PCL_ChkUnitDig
        JMP     SHORT PCL_OptUnit
PCL_ChkUnitDig:
        MOV     AL, [SI]
        CMP     AL, '0'
        JB      PCL_Next
        CMP     AL, '1'
        JA      PCL_Next
        SUB     AL, '0'
        MOV     [TargetUnit], AL
        INC     SI
        JMP     SHORT PCL_Next

PCL_SkipWord:
        LODSB
        CMP     AL, 0Dh
        JE      PCL_Done
        CMP     AL, ' '
        JE      PCL_Next
        CMP     AL, 09h
        JE      PCL_Next
        JMP     SHORT PCL_SkipWord

PCL_Switch:
        LODSB
        CMP     AL, 0Dh
        JE      PCL_Done
        CMP     AL, '?'
        JE      PCL_Help
        AND     AL, 0DFh
        CMP     AL, 'H'
        JE      PCL_Help
        CMP     AL, 'B'
        JE      PCL_Baud
        CMP     AL, 'P'
        JE      PCL_Port
        JMP     SHORT PCL_Next

PCL_Help:
        MOV     DX, OFFSET HelpMsg
        MOV     AH, 09h
        INT     21h
        MOV     AX, 4C00h
        INT     21h

PCL_Baud:
        CMP     BYTE PTR [SI], ':'
        JNE     PCL_Next
        INC     SI
        CALL    ParseDec32
        CMP     EAX, 9600
        JE      PCL_B9600
        CMP     EAX, 28800
        JE      PCL_B28800
        CMP     EAX, 57600
        JE      PCL_B57600
        CMP     EAX, 115200
        JE      PCL_B115200
        JMP     PCL_Next
PCL_B9600:
        MOV     WORD PTR [BaudDiv], 12
        JMP     PCL_Next
PCL_B28800:
        MOV     WORD PTR [BaudDiv], 4
        JMP     PCL_Next
PCL_B57600:
        MOV     WORD PTR [BaudDiv], 2
        JMP     PCL_Next
PCL_B115200:
        MOV     WORD PTR [BaudDiv], 1
        JMP     PCL_Next

PCL_Port:
        CMP     BYTE PTR [SI], ':'
        JNE     PCL_Next
        INC     SI
        MOV     AL, [SI]
        AND     AL, 0DFh
        CMP     AL, 'C'
        JNE     PCL_HexPort
        MOV     AL, [SI+3]
        SUB     AL, '1'
        CMP     AL, 3
        JA      PCL_Next
        MOVZX   BX, AL
        SHL     BX, 1
        PUSH    ES
        XOR     AX, AX
        MOV     ES, AX
        MOV     AX, ES:[0400h+BX]
        POP     ES
        OR      AX, AX
        JZ      PCL_Next
        MOV     [ComBase], AX
        ADD     SI, 4
        JMP     PCL_Next

PCL_HexPort:
        XOR     DX, DX
        MOV     CX, 4
PCL_HexLoop:
        LODSB
        CMP     AL, '0'
        JB      PCL_HexSave
        CMP     AL, '9'
        JBE     PCL_HexDig
        AND     AL, 0DFh
        CMP     AL, 'A'
        JB      PCL_HexSave
        CMP     AL, 'F'
        JA      PCL_HexSave
        SUB     AL, 'A' - 10
        JMP     SHORT PCL_HexShl
PCL_HexDig:
        SUB     AL, '0'
PCL_HexShl:
        SHL     DX, 4
        OR      DL, AL
        LOOP    PCL_HexLoop
PCL_HexSave:
        OR      DX, DX
        JZ      PCL_Next
        MOV     [ComBase], DX
        JMP     PCL_Next

PCL_Done:
        RET
ParseCmdLine    ENDP

; ============================================================================
; Fletcher-16 & Low-Level UART Routines (Exact Match to COMDRV.SYS v2.7)
; ============================================================================
CalcFletcher16  PROC    NEAR
        PUSH    EBX
        PUSH    ECX
        PUSH    EDX
        PUSH    SI

        MOV     EBX, 0000FFFFh
        MOV     EDX, 0000FFFFh
        SHR     CX, 1
CF_Loop:
        MOVZX   EAX, WORD PTR [SI]
        ADD     SI, 2
        ADD     EBX, EAX
        ADD     EDX, EBX
        LOOP    CF_Loop

        MOV     EAX, EBX
        SHR     EAX, 16
        AND     EBX, 0000FFFFh
        ADD     EBX, EAX
        MOV     EAX, EBX
        SHR     EAX, 16
        AND     EBX, 0000FFFFh
        ADD     EBX, EAX

        MOV     EAX, EDX
        SHR     EAX, 16
        AND     EDX, 0000FFFFh
        ADD     EDX, EAX
        MOV     EAX, EDX
        SHR     EAX, 16
        AND     EDX, 0000FFFFh
        ADD     EDX, EAX

        MOV     AX, BX
        SHL     AX, 8
        MOV     CX, BX
        AND     CX, 0FF00h
        XOR     AX, CX

        MOV     CX, DX
        SHR     CX, 8
        AND     DX, 00FFh
        XOR     CX, DX

        ADD     AX, CX

        POP     SI
        POP     EDX
        POP     ECX
        POP     EBX
        RET
CalcFletcher16  ENDP

RecvSectorFletcher PROC NEAR
        PUSH    SI
        MOV     SI, DI
        MOV     CX, 512
RSF_RxLoop:
        CALL    UartRecvByte
        JC      RSF_Fail
        MOV     [DI], AL
        INC     DI
        LOOP    RSF_RxLoop

        CALL    UartRecvByte
        JC      RSF_Fail
        MOV     BL, AL
        CALL    UartRecvByte
        JC      RSF_Fail
        MOV     BH, AL

        MOV     CX, 512
        CALL    CalcFletcher16
        CMP     AX, BX
        JNE     RSF_Fail

        POP     SI
        CLC
        RET
RSF_Fail:
        POP     SI
        STC
        RET
RecvSectorFletcher ENDP

GetBiosTicks    PROC    NEAR
        PUSH    DS
        XOR     AX, AX
        MOV     DS, AX
        MOV     AX, DS:[046Ch]
        POP     DS
        RET
GetBiosTicks    ENDP

InitUart        PROC    NEAR
        IN      AL, 21h
        OR      AL, 18h
        OUT     21h, AL

        MOV     DX, [ComBase]
        INC     DX
        XOR     AL, AL
        OUT     DX, AL

        ADD     DX, 2
        MOV     AL, 80h
        OUT     DX, AL

        MOV     DX, [ComBase]
        MOV     AX, [BaudDiv]
        OUT     DX, AL
        INC     DX
        MOV     AL, AH
        OUT     DX, AL

        ADD     DX, 2
        MOV     AL, 03h
        OUT     DX, AL

        DEC     DX
        MOV     AL, 07h
        OUT     DX, AL

        ADD     DX, 2
        MOV     AL, 03h
        OUT     DX, AL
        RET
InitUart        ENDP

DrainUartRx     PROC    NEAR
        MOV     CX, 64
        MOV     DX, [ComBase]
        ADD     DX, 5
DUR_Loop:
        IN      AL, DX
        TEST    AL, 01h
        JZ      DUR_Done
        SUB     DX, 5
        IN      AL, DX
        ADD     DX, 5
        LOOP    DUR_Loop
DUR_Done:
        RET
DrainUartRx     ENDP

UartSendByte    PROC    NEAR
        PUSH    BX
        PUSH    ECX
        PUSH    DX
        PUSH    AX

        CALL    GetBiosTicks
        MOV     BX, AX
        MOV     ECX, 500000
        MOV     DX, [ComBase]
        ADD     DX, 5
USB_Wait:
        IN      AL, DX
        TEST    AL, 20h
        JNZ     USB_Send
        DEC     ECX
        JZ      USB_Timeout
        CALL    GetBiosTicks
        SUB     AX, BX
        CMP     AX, 55
        JB      USB_Wait

USB_Timeout:
        POP     AX
        POP     DX
        POP     ECX
        POP     BX
        STC
        RET

USB_Send:
        POP     AX
        MOV     DX, [ComBase]
        OUT     DX, AL
        POP     DX
        POP     ECX
        POP     BX
        CLC
        RET
UartSendByte    ENDP

UartRecvByte    PROC    NEAR
        PUSH    BX
        PUSH    ECX
        PUSH    DX

        CALL    GetBiosTicks
        MOV     BX, AX
        MOV     ECX, 1000000
        MOV     DX, [ComBase]
        ADD     DX, 5
URB_Wait:
        IN      AL, DX
        TEST    AL, 01h
        JNZ     URB_Read
        DEC     ECX
        JZ      URB_Timeout
        CALL    GetBiosTicks
        SUB     AX, BX
        CMP     AX, 55
        JB      URB_Wait

URB_Timeout:
        POP     DX
        POP     ECX
        POP     BX
        STC
        RET

URB_Read:
        MOV     DX, [ComBase]
        IN      AL, DX
        POP     DX
        POP     ECX
        POP     BX
        CLC
        RET
UartRecvByte    ENDP

; ============================================================================
; Formatting Helpers
; ============================================================================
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

PrintDec32      PROC    NEAR
        XOR     CX, CX
        MOV     EBX, 10
PD32_Div:
        XOR     EDX, EDX
        DIV     EBX
        PUSH    DX
        INC     CX
        OR      EAX, EAX
        JNZ     PD32_Div
PD32_Out:
        POP     DX
        ADD     DL, '0'
        MOV     AH, 02h
        INT     21h
        LOOP    PD32_Out
        RET
PrintDec32      ENDP

FormatHex16     PROC    NEAR
        MOV     CX, 4
FH16_Loop:
        ROL     AX, 4
        MOV     DL, AL
        AND     DL, 0Fh
        ADD     DL, '0'
        CMP     DL, '9'
        JBE     FH16_Store
        ADD     DL, 7
FH16_Store:
        MOV     [DI], DL
        INC     DI
        LOOP    FH16_Loop
        RET
FormatHex16     ENDP

FormatBaudStr   PROC    NEAR
        MOV     AX, [BaudDiv]
        CMP     AX, 1
        JE      FBS_115200
        CMP     AX, 2
        JE      FBS_57600
        CMP     AX, 4
        JE      FBS_28800
        MOV     SI, OFFSET Str9600
        JMP     SHORT FBS_Copy
FBS_115200:
        MOV     SI, OFFSET Str115200
        JMP     SHORT FBS_Copy
FBS_57600:
        MOV     SI, OFFSET Str57600
        JMP     SHORT FBS_Copy
FBS_28800:
        MOV     SI, OFFSET Str28800
FBS_Copy:
        MOV     CX, 6
        REP     MOVSB
        RET
FormatBaudStr   ENDP

Str115200       DB      '115200'
Str57600        DB      ' 57600'
Str28800        DB      ' 28800'
Str9600         DB      '  9600'

FormatDec16Right4 PROC  NEAR
        MOV     BYTE PTR [DI], ' '
        MOV     BYTE PTR [DI+1], ' '
        MOV     BYTE PTR [DI+2], ' '
        MOV     BYTE PTR [DI+3], '0'
        ADD     DI, 3
        MOV     BX, 10
FD16_Loop:
        XOR     DX, DX
        DIV     BX
        ADD     DL, '0'
        MOV     [DI], DL
        DEC     DI
        OR      AX, AX
        JNZ     FD16_Loop
        RET
FormatDec16Right4 ENDP

CODE    ENDS
        END     Start

