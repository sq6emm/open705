// crt0 for selcc output on the ADSP-21478 standalone runner (EXPERIMENT; Selache/ADI syntax,
// assembled by selas in ISA mode). Sets the SHARC+ C-ABI constants as fix2147x.py re-defines them
// for the "sparse byte model": every byte address of the SHARC+ program is one 21478 word address,
// a 32-bit object occupies every 4th word. Hence M6 = +4, M7 = -4 (were +1 / -1, scaled by the
// SHARC+ DAGs in byte space), M12 = +4 (stands in for M14 in data post-modifies; M14 = +1 stays
// for the return jump), stack pointer stepping by 4.
#define EXIT_SLOT  0x000C0000
#define STACK_TOP  0x000C3FF8
.SECTION/PM seg_crt0;
.EXTERN main.;
.GLOBAL start;
start:
      BIT CLR MODE1 0x0120E003;      // CBUFEN | PEYEN | TRUNC | SSE | ALUSAT | BR0 | BR8
      BIT SET MODE1 0x00010000;      // RND32
      L0 = 0;  L1 = 0;  L2 = 0;  L3 = 0;  L4 = 0;  L5 = 0;  L6 = 0;  L7 = 0;
      L8 = 0;  L9 = 0;  L10 = 0; L11 = 0; L12 = 0; L13 = 0; L14 = 0; L15 = 0;
      M5 = 0;  M6 = 4;  M7 = -4;
      M12 = 4; M13 = 0; M14 = 1; M15 = -1;
      I7 = STACK_TOP;
      I6 = I7;
      R4 = 0;
      R8 = 0;
      JUMP main. (DB);
         DM(I7, M7) = 0;
         DM(I7, M7) = .after_main-1;
.after_main:
      DM(EXIT_SLOT) = R0;
      DM(EXIT_SLOT + 1) = I7;
.GLOBAL cc_halt;
cc_halt:
      IDLE;
      JUMP cc_halt;
