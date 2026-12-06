#include "ped_scan.h"
#include "performance_mode.h"

namespace
{
using performance::enabled;

const unsigned kNativeMinX = 0x5FFAF5;
const unsigned kNativeMinY = 0x5FFB53;
const unsigned kNativeMaxX = 0x5FFBAE;
const unsigned kNativeMaxY = 0x5FFC0C;
const unsigned kFastMinX = 0x5FFB15;
const unsigned kFastMinY = 0x5FFB73;
const unsigned kFastMaxX = 0x5FFBCC;
const unsigned kFastMaxY = 0x5FFC2B;

const unsigned kBeginLinearSearch = 0x5FFD53;
const unsigned kInsertCandidate = 0x5FFDFB;
const unsigned kSkipCandidate = 0x5FFD74;
const unsigned kNextCandidate = 0x5FFD76;
const unsigned kReadScanCode = 0x5FFC3F;
const unsigned kCheckScanCode = 0x5FFCD9;
const unsigned kCalculateDistance = 0x5FFD02;
const float kDistanceMargin = 1.0f + 1.0f / 262144.0f;
const float kMinimumSquaredDistance = 1.0e-30f;
}

namespace crowd
{
// The displaced instructions load a coordinate or range and reserve the
// native floor() argument on the stack. The off route replays both.
#define SECTOR_LIMIT(name, source, original, optimized) \
    __declspec(naked) void name()                        \
    {                                                    \
        __asm cmp dword ptr [enabled], 0                 \
        __asm je stock                                   \
        __asm jmp dword ptr [optimized]                  \
        __asm stock:                                     \
        __asm fld dword ptr [source]                     \
        __asm sub esp, 8                                 \
        __asm jmp dword ptr [original]                   \
    }

SECTOR_LIMIT(MinSectorX, esi, kNativeMinX, kFastMinX)
SECTOR_LIMIT(MinSectorY, esi+4, kNativeMinY, kFastMinY)
SECTOR_LIMIT(MaxSectorX, esp+10h, kNativeMaxX, kFastMaxX)
SECTOR_LIMIT(MaxSectorY, esp+10h, kNativeMaxY, kFastMaxY)
#undef SECTOR_LIMIT

__declspec(naked) void InitializeDistanceScan()
{
    __asm {
        xor ecx, ecx
        cmp dword ptr [enabled], 0
        je readScanCode
        // The scanner has consumed its ped pointer. Its low byte now holds
        // the player flag, and the next byte is unused for the rest of the scan.
        // Leave unmasked floating-point environments on the stock path.
        sub esp, 4
        fnstcw word ptr [esp]
        movzx eax, word ptr [esp]
        stmxcsr dword ptr [esp]
        mov edx, dword ptr [esp]
        add esp, 4
        and eax, 3Fh
        and edx, 1F80h
        cmp eax, 3Fh
        jne readScanCode
        cmp edx, 1F80h
        sete cl
    readScanCode:
        mov byte ptr [esp+7Dh], cl
        mov ax, word ptr ds:[0B7CD78h]
        jmp dword ptr [kReadScanCode]
    }
}

__declspec(naked) void ScanDenseSector()
{
    __asm {
        cmp dword ptr [esp+14h], 16
        jne nativeScan
        cmp byte ptr [esp+7Dh], 0
        je nativeScan

        mov eax, [esp+18h]
        movups xmm1, [eax]
        movss xmm3, dword ptr [esp+70h]
        maxss xmm3, dword ptr [kMinimumSquaredDistance]
        mulss xmm3, dword ptr [kDistanceMargin]
        xor ecx, ecx
        cmp dword ptr [esp+78h], 1
        jne beginScan
        cmp byte ptr [esp+7Ch], 0
        sete cl

    beginScan:
        mov ax, word ptr ds:[0B7CD78h]
    next:
        mov edi, [ebp]
        mov ebp, [ebp+4]
        cmp word ptr [edi+2Ch], ax
        je skipCandidate
        mov word ptr [edi+2Ch], ax
        test ecx, ecx
        jz distance
        cmp dword ptr [edi+530h], 55
        je skipCandidate

    distance:
        // Use SSE only to reject candidates clearly farther than rank 16.
        // The margin covers opposing rounding modes and differences in x87
        // precision. The floor keeps underflow and DAZ away from the cutoff.
        // Every candidate close to the cutoff still uses the native x87 math.
        mov edx, [edi+14h]
        lea esi, [edi+4]
        test edx, edx
        lea edx, [edx+30h]
        cmovz edx, esi
        movups xmm0, [edx]
        subps xmm0, xmm1
        mulps xmm0, xmm0
        movhlps xmm2, xmm0
        addss xmm2, xmm0
        shufps xmm0, xmm0, 55h
        addss xmm2, xmm0
        ucomiss xmm2, xmm3
        jbe nativeDistance

    skipCandidate:
        test ebp, ebp
        jnz next
        jmp dword ptr [kNextCandidate]

    nativeDistance:
        jmp dword ptr [kCalculateDistance]

    nativeScan:
        mov edi, [ebp]
        mov ax, word ptr ds:[0B7CD78h]
        jmp dword ptr [kCheckScanCode]
    }
}

__declspec(naked) void FindNearestSlot()
{
    __asm {
        // The scanner holds the squared distance in st(0). Its occupied
        // ranks use float storage, so each comparison must use x87 here.
        cmp dword ptr [esp+14h], 16
        jne notFull
        cmp byte ptr [esp+7Dh], 0
        je notFull

        fcom dword ptr [esp+70h]
        fnstsw ax
        test ah, 5
        jp reject

        // The candidate improves at least one rank. Find the first strictly
        // greater stored distance with the game's original tie behavior.
        xor esi, esi
        mov edx, 8
        fcom dword ptr [esp+50h]
        fnstsw ax
        test ah, 5
        cmovp esi, edx

        lea edx, [esi+4]
        fcom dword ptr [esp+esi*4+40h]
        fnstsw ax
        test ah, 5
        cmovp esi, edx

        lea edx, [esi+2]
        fcom dword ptr [esp+esi*4+38h]
        fnstsw ax
        test ah, 5
        cmovp esi, edx

        lea edx, [esi+1]
        fcom dword ptr [esp+esi*4+34h]
        fnstsw ax
        test ah, 5
        cmovp esi, edx
        jmp dword ptr [kInsertCandidate]

    reject:
        jmp dword ptr [kSkipCandidate]

    notFull:
        xor esi, esi
        lea ecx, [ebx+0Ch]
        jmp dword ptr [kBeginLinearSearch]
    }
}
}
