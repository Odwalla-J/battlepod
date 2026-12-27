/* battlepod - VWE cockpit bring-up harness (phase 0).
 *
 * Loads a pod image set exactly as the VWE "Load" scripts describe, runs the
 * 68020, and reports every bus access that falls outside declared RAM. The
 * point is to discover the cockpit CPU board's device map by observation,
 * since no schematic survives.
 *
 * Nothing here contains or embeds VWE material; it reads the operator's own
 * extraction of the release at runtime.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <ctype.h>
#include <dirent.h>
#include <stdarg.h>
#include <time.h>

#include "m68k.h"
#include "rio.h"
#include "mesh.h"
#include "raster.h"
#include "rig.h"
#include "scene.h"

/* ---------------------------------------------------------------- memory */

#define PAGE_BITS 16
#define PAGE_SIZE (1u << PAGE_BITS)
#define NPAGES    (1u << (32 - PAGE_BITS))

static uint8_t  *g_page[NPAGES];
static uint32_t  g_openbus = 0xFFFFFFFFu;

static void ram_add(uint32_t base, uint32_t len)
{
	uint64_t a = base, end = (uint64_t)base + len;
	for (a &= ~(uint64_t)(PAGE_SIZE - 1); a < end; a += PAGE_SIZE) {
		uint32_t pg = (uint32_t)(a >> PAGE_BITS);
		if (pg >= NPAGES) break;
		if (!g_page[pg]) {
			g_page[pg] = calloc(1, PAGE_SIZE);
			if (!g_page[pg]) { fprintf(stderr, "out of memory\n"); exit(1); }
		}
	}
}

static int mapped(uint32_t a) { return g_page[a >> PAGE_BITS] != NULL; }

/* ------------------------------------------------------- unmapped access log */

#define HITCAP 65536		/* power of two; also the entry cap */

typedef struct {
	uint32_t addr;
	uint32_t reads, writes;
	uint32_t first_pc;
	uint32_t last_write;
	uint8_t  sizes;		/* bit0 = byte, bit1 = word, bit2 = long */
	uint8_t  used, wrote;
} Hit;

static Hit      g_hit[HITCAP];
static uint32_t g_nhit, g_hit_dropped;
static uint32_t g_reads_total, g_writes_total;
static int      g_note_flag;	/* set by note(), consumed by the trace loop */
static uint32_t g_note_addr;
static uint32_t g_vector_hit;	/* address of an unmapped vector-table fetch */
static uint32_t g_vbr;		/* vector base; the pod's monitor puts it in RAM */
static uint32_t g_vecfetch;	/* last vector-table read, mapped or not */
static unsigned g_dis_cpu = M68K_CPU_TYPE_68040;  /* disassemble with the FPU decoded */

/* --watch: log accesses inside a region that is mapped RAM, which the unmapped
 * log never sees. Pointed at a loaded resource it shows which offsets the
 * firmware actually reads, and from where. */
static uint32_t g_watch_base, g_watch_len;
static char g_banner[512];	/* 'W' from the hub: a result over the view */
static char g_caption[160];	/* 'C' from the hub: a line over the top of the view */

/* `--watch` reports reads, and reads only, because a write to mapped memory
 * takes the fast path and returns before anything is noted. That is the wrong
 * half for the question that keeps coming up: not "was this value consulted"
 * but "where did it come from". The entity pointer table has 231 references in
 * the ROM and reading them was never going to say which one sets a class.
 *
 * So: a write trap. Any write into the range is printed with the pc that made
 * it, capped so a mistake costs a screenful rather than a log file. */
#define WTRAP_MAX 20000
static uint32_t g_wtrap_base, g_wtrap_len;
static unsigned g_wtrap_n;

/* MC68681 DUART, the cockpit's two serial ports. Register N sits at BASE+N*2,
 * channel A at registers 0-7 and channel B at 8-15, which is how the ROM's
 * driver addresses it:
 *
 *   channel A   status 0x11002  data 0x11006   (Remote I/O board, 9600)
 *   channel B   status 0x11012  data 0x11016   (console, 19200)
 *
 * Only what the driver touches is modelled: the status bits it polls, and the
 * receive and transmit holding registers. Channel B carries the firmware's own
 * narration, and its receiver is what drives the built-in diagnostic monitor. */

#define DUART_SR_RXRDY 0x01
#define DUART_SR_TXRDY 0x04
#define DUART_SR_TXEMT 0x08

#define CONCAP 262144

static uint32_t g_duart;		/* base address, 0 = not modelled */
static char     g_conbuf[CONCAP];	/* channel B output: the console */
static size_t   g_conlen;
/* Channel A output, the Remote I/O protocol. The first RIOCAP bytes are
 * kept for the end-of-run report; the stream itself goes through a ring that
 * every consumer - the panel windows, --rio-dump, --rio-port - reads with a
 * cursor of its own (rio_since). g_rio_tx counts every byte ever sent. */
#define RIOCAP  8192
#define RIORING 65536			/* a power of two */
static uint8_t  g_riobuf[RIOCAP];
static uint8_t  g_rioring[RIORING];
static uint32_t g_rio_tx;
static FILE    *g_riodump_f;

/* A real 68681 takes a byte time to send each byte, and the firmware relies
 * on it: rio_send enables the transmitter one instruction before it marks
 * the link busy, and a transmitter that is ready again at once drains the
 * queue in between, switches itself off, and leaves the busy flag set for
 * ever (docs/COCKPIT_INTERFACE.md, Defects, 1). So after each byte channel A
 * is busy for a byte time, in instructions: --rio-baud sets the line speed
 * it is worked out from, a calibration rather than a measurement. 0 is the
 * old infinitely fast transmitter. */
static unsigned g_rio_baud = 9600;
static uint32_t g_rio_byte;		/* instructions per byte, from the baud */
static uint32_t g_txbusy;		/* instructions until TxRDYA comes back */

static const char *g_in[2];		/* pending receive data, per channel */
static size_t      g_inlen[2], g_inpos[2];

/* Interrupt state. The firmware masks everything at reset, then enables
 * IMR = 0x03 - channel A transmit and receive - and drives the Remote I/O
 * board entirely from the interrupt handler. */
static unsigned g_imr;			/* interrupt mask register */
static unsigned g_ivr = 0x0F;		/* interrupt vector register, reset value */
static int      g_txena[2];		/* transmitter enabled, per channel */

/* --rio-late holds the panel's input back until every queued packet has been
 * delivered: a control report only means something once the pod has a Mech
 * to steer, and before the link that is slot 0. The number is how many
 * polls of the quiet wire to wait after that. */
static int      g_rio_late;
static int      g_pkt_delivered;
static unsigned g_npkts;
static unsigned g_pkt_next;		/* the next queued packet to arm */
static int      g_pkt_skip, g_pkt_null;
static unsigned g_pkt_queued;		/* every packet ever queued, for the report */
static int      g_net;			/* --net: packets and panel input from a hub */
static void net_send_packet(uint32_t node, const uint8_t *d, uint32_t n);
static void rx_append(const uint8_t *d, size_t n);
static uint32_t g_clock_val, g_clock_wall;	/* the timebase; see --clock */
static int      g_clock_rt;

static int rx_pending(int chan)
{
	if (chan == 0 && g_rio_late && g_pkt_delivered <= (int)g_npkts + g_rio_late)
		return 0;
	return g_inpos[chan] < g_inlen[chan];
}

/* Register number 0-15, or -1 if the address is not ours. */
static int duart_reg(uint32_t a)
{
	if (!g_duart || a < g_duart || a >= g_duart + 0x20 || (a & 1)) return -1;
	return (int)((a - g_duart) >> 1);
}

/* MC68681 interrupt status: bit 0 TxRDYA, 1 RxRDYA, 4 TxRDYB, 5 RxRDYB.
 * TxRDY tracks whether that channel's transmitter is enabled - which is what
 * makes the firmware's "disable the transmitter when the queue drains" idiom
 * work - and, on channel A, whether the last byte has had its byte time. */
static unsigned duart_isr(void)
{
	return (g_txena[0] && !g_txbusy ? 0x01u : 0)
	     | (rx_pending(0)  ? 0x02u : 0)
	     | (g_txena[1]     ? 0x10u : 0)
	     | (rx_pending(1)  ? 0x20u : 0);
}

static int duart_irq(void) { return g_duart && (duart_isr() & g_imr) != 0; }

static int duart_read(uint32_t a, unsigned *out)
{
	int reg = duart_reg(a), chan = reg >> 3;
	if (reg < 0) return 0;

	switch (reg & 7) {
	case 1:					/* SRA / SRB */
		*out = (g_txena[chan] && !(chan == 0 && g_txbusy) ? DUART_SR_TXRDY | DUART_SR_TXEMT : 0)
		     | (rx_pending(chan) ? DUART_SR_RXRDY : 0);
		return 1;
	case 3:					/* RBA / RBB */
		*out = rx_pending(chan) ? (unsigned char)g_in[chan][g_inpos[chan]++] : 0;
		return 1;
	case 5:
		*out = (reg == 5) ? duart_isr() : 0;	/* reg 5 ISR; reg 13 is the input port */
		return 1;
	}
	*out = 0;
	return 1;
}

static int duart_write(uint32_t a, unsigned v)
{
	int reg = duart_reg(a), chan = reg >> 3;
	if (reg < 0) return 0;

	switch (reg & 7) {
	case 2:					/* CRA / CRB - command register */
		if (v & 0x04) g_txena[chan] = 1;	/* enable transmitter  */
		if (v & 0x08) g_txena[chan] = 0;	/* disable transmitter */
		break;
	case 3:					/* TBA / TBB - transmit */
		if (chan == 1) {
			if (g_conlen < CONCAP - 1) g_conbuf[g_conlen++] = (char)(v & 0xFF);
		} else {
			if (g_rio_tx < RIOCAP) g_riobuf[g_rio_tx] = (uint8_t)v;
			g_rioring[g_rio_tx & (RIORING - 1)] = (uint8_t)v;
			g_rio_tx++;
			if (g_riodump_f) fputc((int)(v & 0xFF), g_riodump_f);
			g_txbusy = g_rio_byte;
		}
		break;
	case 4:
		if (reg == 12) g_ivr = v & 0xFF;	/* reg 4 is ACR; reg 12 is the vector */
		break;
	case 5:
		if (reg == 5) g_imr = v & 0xFF;		/* reg 5 IMR; reg 13 is OPCR */
		break;
	}
	return 1;
}

/* The renderer finishes a frame by interrupting. Its handler is on vector
 * 0x42, it reads the cause out of bits 4-6 of the word at 0x3800001C, and it
 * acknowledges by clearing bit 7 of that word. Cause 0x50 is frame-complete:
 * the arm stamps the timebase into 0x0217A326, which `Async_Render` clears on
 * the way out and which the end-of-frame code waits on. Without it the pod
 * builds one frame and waits for ever. */
#define RIRQ_CSR    0x3800001Cu
#define RIRQ_VECTOR 0x42
#define RIRQ_DONE   0x00D0u	/* bit 7 pending, bits 4-6 cause 0x50 */

/* A render cannot complete instantly. `Async_Render` rings the doorbell and
 * then, two instructions later, clears the render-done flag the completion
 * interrupt sets - so an interrupt taken at the doorbell is wiped by the clear
 * that follows it, and the pod waits for ever for a frame it already finished.
 * The board took milliseconds; anything past that clear will do. This is a
 * calibration knob, not a constant: --rirq LEVEL:DELAY sets it. */
#define RIRQ_DELAY 20000	/* instructions */

static int g_rirq;		/* interrupt level, 0 = off */
static int g_rirq_delay = RIRQ_DELAY;
static int g_rirq_pending;	/* instructions left before the line goes up */
static uint32_t g_rirq_next;	/* --realtime: the timebase before which no frame completes */
static int g_frame_gap = 3;	/* hundredths between frames, at least (BATTLEPOD_FRAME_GAP) */

static int rirq_asserted(void);

/* Musashi asks what vector to use when it takes the interrupt. The 68681 is
 * programmed for vectored interrupts, so answer with whatever the firmware
 * wrote to the interrupt vector register. */
int bp_int_ack(unsigned int level)
{
	if (g_rirq && (int)level == g_rirq && rirq_asserted()) return RIRQ_VECTOR;
	return (int)g_ivr;
}

/* Turn the usual backslash escapes in a --duart-in argument into real bytes.
 * The monitor reads one character at a time and wants a carriage return. */
static char *unescape(const char *s)
{
	char *out = malloc(strlen(s) + 1), *w = out;
	for (; *s; s++) {
		if (*s != '\\' || !s[1]) { *w++ = *s; continue; }
		switch (*++s) {
		case 'r': *w++ = '\r'; break;
		case 'n': *w++ = '\n'; break;
		case 't': *w++ = '\t'; break;
		case '0': *w++ = '\0'; break;
		default:  *w++ = *s;   break;
		}
	}
	*w = 0;
	return out;
}


/* ------------------------------------------------- remote i/o decoder */

/* Turn the captured channel A byte stream back into cockpit panel state. The
 * decoder itself lives in src/rio.h, because the panel renderer consumes the
 * same bytes: that stream is the seam, not an interface of ours. */

#ifdef BATTLEPOD_SDL
static struct rio_panel g_panel;	/* what the panel windows draw */
#endif
static const char *g_riodump;

/* The bytes sent since a consumer's cursor, up to max, and the cursor moved
 * past them. One that fell more than the ring behind loses the oldest. */
static uint32_t rio_since(uint32_t *cur, uint8_t *out, uint32_t max)
{
	uint32_t n, i;

	if (g_rio_tx - *cur > RIORING) *cur = g_rio_tx - RIORING;
	n = g_rio_tx - *cur;
	if (n > max) n = max;
	for (i = 0; i < n; i++) out[i] = g_rioring[(*cur + i) & (RIORING - 1)];
	*cur += n;
	return n;
}

/* A panel kept up to date from the stream: what it has not yet walked - a
 * message cut short by the poll - is held over to the next call. */
struct rio_reader {
	uint32_t cur;
	uint32_t npend;
	uint8_t  pend[4096];
};

static void rio_feed(struct rio_reader *r, struct rio_panel *p)
{
	for (;;) {
		uint32_t got = rio_since(&r->cur, r->pend + r->npend, sizeof r->pend - r->npend);
		uint32_t used;
		if (!got) return;
		r->npend += got;
		used = rio_walk(p, r->pend, r->npend);
		if (!used && r->npend == sizeof r->pend) used = r->npend;	/* never wedge */
		memmove(r->pend, r->pend + used, r->npend - used);
		r->npend -= used;
	}
}

/* The whole run's panel state, for the report. */
static struct rio_panel g_rio_all;
static struct rio_reader g_rio_all_r;
/* Look at memory when the run ends. --watch says what touched an address and
 * --tap says what the registers held somewhere; this just reads, which is what
 * checking a configuration byte wants. */
#define PEEKS 32
static uint32_t g_peek[PEEKS], g_peekn[PEEKS];
static int g_peeks;

static void peek_report(void)
{
	int i;
	uint32_t j;

	for (i = 0; i < g_peeks; i++) {
		printf("peek %08X:", g_peek[i]);
		for (j = 0; j < g_peekn[i]; j++) {
			if (j % 16 == 0) printf("\n  %04X ", j);
			printf(" %02X", (unsigned)m68k_read_memory_8(g_peek[i] + j));
		}
		printf("\n");
	}
}
static const char *g_liveframes;

static void rio_report(void)
{
	const struct rio_panel *p = &g_rio_all;
	int i, any;

	rio_feed(&g_rio_all_r, &g_rio_all);

	printf("\nremote i/o: %u frames decoded%s\n", p->frames,
	       p->bad ? " (checksum or framing errors)" : "");
	if (p->raw)
		printf("remote i/o: %u raw messages (a game's unframed stream)\n", p->raw);

	any = 0;
	for (i = 0; i < RIO_LAMP_MAX; i++)
		if (p->lamp_set[i]) { printf("  lamp %02X brightness %02X\n", i, p->lamp[i]); any = 1; }
	for (i = RIO_DEV_LO; i < RIO_DEV_HI; i++)
		if (p->bar_set[i]) { printf("  bargraph %02X bars %u\n", i, p->bar[i]); any = 1; }
	for (i = RIO_DEV_LO; i < RIO_DEV_HI; i++)
		if (p->text_set[i]) { printf("  display %02X \"%.8s\"\n", i, p->text[i]); any = 1; }
	for (i = RIO_DEV_LO; i < RIO_DEV_HI; i++)
		if (p->field_set[i]) { printf("  field %02X \"%.2s\"\n", i, p->field[i]); any = 1; }
	for (i = 0; i < 6; i++)
		if (p->ctl[i]) printf("  %02X sent %u times\n", 0xD5 + i, p->ctl[i]);
	if (!any) printf("  no panel state changed\n");
}

/* Hand the raw stream to a file so the panel renderer can be driven from a
 * capture with no emulator running - which is the point of keeping the seam
 * at the wire. */
static void rio_dump(const char *path)
{
	if (!g_riodump_f) return;
	fclose(g_riodump_f);
	g_riodump_f = NULL;
	printf("remote i/o: %u bytes written to %s\n", g_rio_tx, path);
}

/* Stop and look when the firmware reaches an address.
 *
 * --watch says what touched a region of memory; this says what the registers
 * held when execution arrived somewhere. That is what reading a routine's
 * arguments needs: the packet sender takes its buffer as a stack argument, so
 * the only way to see a packet the pod is about to transmit is to be standing
 * at the door when it goes out. */

#define TAPS 32
/* Write a longword the first time execution reaches an address. The pod's
 * own network identity is cleared by the firmware's startup and then never
 * written again - it is configuration, and it arrives from outside - so
 * supplying it before the run is useless and supplying it after is what a
 * configured pod looks like. */
static uint32_t g_setat_pc[TAPS], g_setat_addr[TAPS], g_setat_val[TAPS];
static uint8_t g_setat_done[TAPS];
static int g_setats;

static uint32_t g_tap[TAPS];
static uint32_t g_taphit[TAPS];
static int g_taps;
static uint32_t g_tapdump;		/* bytes to dump at (A6 + g_tapoff) */
static int32_t  g_tapoff;

static void tap_check(uint32_t pc)
{
	int i;

	for (i = 0; i < g_setats; i++) {
		if (pc != g_setat_pc[i] || g_setat_done[i]) continue;
		m68k_write_memory_32(g_setat_addr[i], g_setat_val[i]);
		g_setat_done[i] = 1;
		printf("set %08X = %08X at pc %08X\n",
		       g_setat_addr[i], g_setat_val[i], pc);
	}

	for (i = 0; i < g_taps; i++) {
		if (pc != g_tap[i]) continue;
		g_taphit[i]++;
		if (g_taphit[i] > 16) return;		/* enough to read */
		printf("tap %08X hit %u\n", pc, g_taphit[i]);
		printf("   d0 %08X d1 %08X d2 %08X d3 %08X\n",
		       m68k_get_reg(NULL, M68K_REG_D0), m68k_get_reg(NULL, M68K_REG_D1),
		       m68k_get_reg(NULL, M68K_REG_D2), m68k_get_reg(NULL, M68K_REG_D3));
		printf("   a0 %08X a1 %08X a6 %08X a7 %08X\n",
		       m68k_get_reg(NULL, M68K_REG_A0), m68k_get_reg(NULL, M68K_REG_A1),
		       m68k_get_reg(NULL, M68K_REG_A6), m68k_get_reg(NULL, M68K_REG_A7));
		if (g_tapdump) {
			uint32_t base = m68k_get_reg(NULL, M68K_REG_A6) + (uint32_t)g_tapoff;
			uint32_t j;
			printf("   at a6%+d (%08X):", (int)g_tapoff, base);
			for (j = 0; j < g_tapdump; j++) {
				if (j % 16 == 0) printf("\n     %04X ", j);
				printf(" %02X", (unsigned)m68k_read_memory_8(base + j));
			}
			printf("\n");
		}
	}
}

/* ------------------------------------------------------------- geometry */

/* The model archive is already in the emulator's memory - the load script puts
 * BattleTech_TI_Res there - so the geometry needs no file of its own. This
 * walks it in place with the parser resmap.py established: sixteen bytes of
 * header, then the body unless the flag byte says it lives elsewhere. */

static uint32_t mesh_be32(uint32_t a)
{
	return ((uint32_t)m68k_read_memory_8(a) << 24) |
	       ((uint32_t)m68k_read_memory_8(a + 1) << 16) |
	       ((uint32_t)m68k_read_memory_8(a + 2) << 8) |
	       m68k_read_memory_8(a + 3);
}

/* Find a type 1 resource by id, copying its body out. Returns its length. */
static uint32_t res_find(uint32_t base, uint32_t limit, uint32_t want, uint32_t type,
			 uint8_t *out, uint32_t cap);

static uint32_t mesh_find(uint32_t base, uint32_t limit, uint32_t want,
			  uint8_t *out, uint32_t cap)
{
	return res_find(base, limit, want, 1, out, cap);
}

/* Resource `want` of `type` out of the archive in emulator memory, inline
 * data only (an alias, which has none, is not followed). */
static uint32_t res_find(uint32_t base, uint32_t limit, uint32_t want, uint32_t type,
			 uint8_t *out, uint32_t cap)
{
	uint32_t at = base;

	while (at + 16 <= base + limit) {
		uint32_t rid = mesh_be32(at), rtype = mesh_be32(at + 4);
		uint32_t flags = mesh_be32(at + 8), count = mesh_be32(at + 12);
		uint32_t inline_len = ((flags & 0xFF) & 0x10) ? 0 : count * 4;
		uint32_t i;

		if (rid == 0xFFFFFFFFu) return 0;
		if (rid == want && rtype == type && inline_len && inline_len <= cap) {
			for (i = 0; i < inline_len; i++)
				out[i] = (uint8_t)m68k_read_memory_8(at + 16 + i);
			return inline_len;
		}
		at += 16 + inline_len;
	}
	return 0;
}

static uint8_t g_meshbuf[1 << 20];
static struct mesh g_mesh;
static uint32_t g_mesh_id;
static int g_mesh_all;
static uint32_t g_rig_id;
static int g_rig_all;		/* which model to decode, 0 for none */
static uint32_t g_mesh_base = 0x02B00000u;

/* Decode one model and say what came out, in the same terms tools/model.py
 * reports so the two can be compared straight across. */
/* Every type 1 model, decoded, in the same terms tools/model.py reports for
 * its "fall" walk. The two are separate ports of one interpreter and have to
 * come out with the same totals; the harness checks both against the same
 * floor, so a port that quietly drops an opcode fails here rather than looking
 * like a rendering bug much later. */
static const uint8_t *res_bytes(uint32_t id, uint32_t *bytes);

static void mesh_all(void)
{
	uint32_t at = g_mesh_base, limit = g_mesh_base + 0x200000u;
	int models = 0;
	long verts = 0, polys = 0, mats = 0;

	while (at + 16 <= limit) {
		uint32_t rid = mesh_be32(at), rtype = mesh_be32(at + 4);
		uint32_t flags = mesh_be32(at + 8), count = mesh_be32(at + 12);
		uint32_t inline_len = ((flags & 0xFF) & 0x10) ? 0 : count * 4;

		if (rid == 0xFFFFFFFFu) break;
		if (rtype == 1 && inline_len && inline_len <= sizeof g_meshbuf) {
			uint32_t i;
			for (i = 0; i < inline_len; i++)
				g_meshbuf[i] = (uint8_t)m68k_read_memory_8(at + 16 + i);
			mesh_run(&g_mesh, g_meshbuf, inline_len);
			models++;
			verts += g_mesh.nvert;
			polys += g_mesh.npoly;
			mats += g_mesh.nmat;
		}
		at += 16 + inline_len;
	}
	/* BATTLEPOD_MESHAUDIT=1: every model as the renderer draws it -
	 * mesh_eval at 5, 60, 300 and 1500 m, its variables 0 - against its
	 * own stated box (header words 9-14: x, y, z, each min and max):
	 * draws nothing at any distance; a face on a corner the model never
	 * placed; a corner outside the box (by more than a tenth of its size
	 * and a metre); an edge longer than the box's own diagonal - which no
	 * face inside the box can have, a stretched polygon. One line for
	 * each model with something to say, then the totals. */
	if (getenv("BATTLEPOD_MESHAUDIT")) {
		static const float dists[4] = { 5.0f, 60.0f, 300.0f, 1500.0f };
		static uint32_t zero[MESH_VARMAX];
		int nm = 0, nempty = 0, nunset = 0, nout = 0, nstretch = 0;
		at = g_mesh_base;
		while (at + 16 <= limit) {
			uint32_t rid = mesh_be32(at), rtype = mesh_be32(at + 4);
			uint32_t flags = mesh_be32(at + 8), count = mesh_be32(at + 12);
			uint32_t inline_len = ((flags & 0xFF) & 0x10) ? 0 : count * 4;
			if (rid == 0xFFFFFFFFu) break;
			if (rtype == 1 && inline_len && inline_len <= sizeof g_meshbuf) {
				uint32_t i, len;
				const uint8_t *data = res_bytes(rid, &len);
				int k, drew = 0, unset = 0, out = 0, stretch = 0, maxp = 0;
				float worst = 0, diag = 0, b[6] = { 0 }, tol[3];
				float ext[6] = { 1e30f, -1e30f, 1e30f, -1e30f, 1e30f, -1e30f };
				if (!data) { at += 16 + inline_len; continue; }
				nm++;
				for (k = 0; k < 4; k++) {
					struct mesh_env env = { zero, 0, dists[k], res_bytes, NULL, 0 };
					int pi;
					mesh_eval(&g_mesh, data, len, &env);
					if (k == 0)
						for (i = 0; i < 6; i++) b[i] = g_mesh.box[i];
					diag = sqrtf((b[1] - b[0]) * (b[1] - b[0]) + (b[3] - b[2]) * (b[3] - b[2]) +
						     (b[5] - b[4]) * (b[5] - b[4]));
					for (i = 0; i < 3; i++) tol[i] = 0.1f * (b[i * 2 + 1] - b[i * 2]) + 1.0f;
					if (g_mesh.npoly || g_mesh.nmark) drew = 1;
					if (g_mesh.npoly > maxp) maxp = g_mesh.npoly;
					for (pi = 0; pi < g_mesh.npoly; pi++) {
						const struct mesh_poly *pp = &g_mesh.poly[pi];
						int e, bad = 0, nv = pp->n < MESH_PIDX ? pp->n : MESH_PIDX;
						for (e = 0; e < nv; e++) {
							int v = pp->v[e], w2 = pp->v[(e + 1) % nv];
							float dx, dy, dz, el;
							if (v >= MESH_VERTS || !g_mesh.vset[v]) { bad = 1; continue; }
							if (g_mesh.vx[v] < ext[0]) ext[0] = g_mesh.vx[v];
							if (g_mesh.vx[v] > ext[1]) ext[1] = g_mesh.vx[v];
							if (g_mesh.vy[v] < ext[2]) ext[2] = g_mesh.vy[v];
							if (g_mesh.vy[v] > ext[3]) ext[3] = g_mesh.vy[v];
							if (g_mesh.vz[v] < ext[4]) ext[4] = g_mesh.vz[v];
							if (g_mesh.vz[v] > ext[5]) ext[5] = g_mesh.vz[v];
							if (g_mesh.vx[v] < b[0] - tol[0] || g_mesh.vx[v] > b[1] + tol[0] ||
							    g_mesh.vy[v] < b[2] - tol[1] || g_mesh.vy[v] > b[3] + tol[1] ||
							    g_mesh.vz[v] < b[4] - tol[2] || g_mesh.vz[v] > b[5] + tol[2]) out++;
							if (w2 >= MESH_VERTS || !g_mesh.vset[w2]) continue;
							dx = g_mesh.vx[v] - g_mesh.vx[w2];
							dy = g_mesh.vy[v] - g_mesh.vy[w2];
							dz = g_mesh.vz[v] - g_mesh.vz[w2];
							el = sqrtf(dx * dx + dy * dy + dz * dz);
							if (diag > 0.5f && el > diag * 1.05f + 1.0f) {
								if (getenv("BATTLEPOD_MESHAUDIT")[0] == '2' && stretch < 6)
									printf("  stretched: model %u at %.0f m, face %d mat %u, corners %d (%.1f %.1f %.1f) - %d (%.1f %.1f %.1f)\n",
									       rid, dists[k], pi, pp->mat, v, g_mesh.vx[v], g_mesh.vy[v], g_mesh.vz[v],
									       w2, g_mesh.vx[w2], g_mesh.vy[w2], g_mesh.vz[w2]);
								stretch++;
								if (el / diag > worst) worst = el / diag;
							}
						}
						unset += bad;
					}
				}
				if (!drew) nempty++;
				if (unset) nunset++;
				if (out) nout++;
				if (stretch) nstretch++;
				if (!drew || unset || out || stretch)
					printf("audit model %u: %s%d faces max; unset-corner faces %d, corners outside box %d, "
					       "stretched edges %d (worst %.1fx diagonal); box x %.1f..%.1f y %.1f..%.1f z %.1f..%.1f; "
					       "drawn x %.1f..%.1f y %.1f..%.1f z %.1f..%.1f\n",
					       rid, drew ? "" : "DRAWS NOTHING, ", maxp, unset, out, stretch, worst,
					       b[0], b[1], b[2], b[3], b[4], b[5], ext[0], ext[1], ext[2], ext[3], ext[4], ext[5]);
				if (out && getenv("BATTLEPOD_MESHAUDIT")[0] == '2') {
					printf("  header");
					for (i = 0; i < 22 && i * 4 + 3 < len; i++)
						printf(" %08X", (uint32_t)data[i * 4] << 24 | (uint32_t)data[i * 4 + 1] << 16 |
						       (uint32_t)data[i * 4 + 2] << 8 | data[i * 4 + 3]);
					printf("\n");
				}
			}
			at += 16 + inline_len;
		}
		printf("audit: %d models; %d draw nothing, %d with faces on unset corners, %d with corners outside their box, "
		       "%d with stretched edges\n", nm, nempty, nunset, nout, nstretch);
	}
	printf("\nmodels decoded in C : %d\n", models);
	printf("vertices decoded in C: %ld\n", verts);
	printf("polygons decoded in C: %ld\n", polys);
	printf("materials decoded in C: %ld\n", mats);
}

static void mesh_report(void)
{
	uint32_t len = mesh_find(g_mesh_base, 0x200000u, g_mesh_id, g_meshbuf, sizeof g_meshbuf);

	if (!len) {
		printf("\nmodel %u: not found in the archive at %08X\n", g_mesh_id, g_mesh_base);
		return;
	}
	mesh_run(&g_mesh, g_meshbuf, len);
	printf("\nmodel %u: %d vertices, %d polygons, %d materials%s\n",
	       g_mesh_id, g_mesh.nvert, g_mesh.npoly, g_mesh.nmat,
	       g_mesh.stopped ? "" : "");
	if (g_mesh.stopped)
		printf("  the walk stopped: %s\n", g_mesh.stopped);
	{
		int k;
		printf("  opcodes:");
		for (k = 0; k < 0x600 / 0x20; k++)
			if (g_mesh.seen_op[k]) printf(" $%03X x%u", k * 0x20, g_mesh.seen_op[k]);
		printf("\n");
	}
}

/* ------------------------------------------------------- whole mechs in C */

static struct rig_part g_pool[RIG_PARTS];
static struct mesh g_rig, g_part;
static struct rig_place g_placed[16];
static int g_nplaced;
static float g_pbox[MESH_NODES][6];	/* where the part on each node ended up */
static uint8_t g_pboxset[MESH_NODES];

/* Decode one part into g_part. Returns zero if it is not there or draws
 * nothing, which is how the pool skips the skeletons themselves. */
static int rig_load(uint32_t id)
{
	uint32_t len = mesh_find(g_mesh_base, 0x200000u, id, g_meshbuf, sizeof g_meshbuf);

	if (!len) return 0;
	mesh_best(&g_part, g_meshbuf, len);
	return g_part.npoly > 0;
}

static void rig_summarise(void)
{
	uint32_t id;

	memset(g_pool, 0, sizeof g_pool);
	for (id = RIG_LO; id <= RIG_HI; id++) {
		struct rig_part *p = &g_pool[id - RIG_LO];
		int i, a, any = 0;

		if (!rig_load(id)) continue;
		for (a = 0; a < 3; a++) { p->lo[a] = 1e30f; p->hi[a] = -1e30f; }
		for (i = 0; i < g_part.top; i++) {
			float v[3];
			if (!g_part.vset[i]) continue;
			v[0] = g_part.vx[i]; v[1] = g_part.vy[i]; v[2] = g_part.vz[i];
			for (a = 0; a < 3; a++) {
				if (v[a] < p->lo[a]) p->lo[a] = v[a];
				if (v[a] > p->hi[a]) p->hi[a] = v[a];
			}
			any = 1;
		}
		if (!any) continue;
		memcpy(p->box, g_part.box, sizeof p->box);
		p->have = 1;
		p->nvert = g_part.nvert;
		p->npoly = g_part.npoly;
		p->self = rig_hash(&g_part, 0);
		p->mirror = rig_hash(&g_part, 1);
	}
}

/* The same part for the other side: its vertices reflected in x. */
static int rig_twin(uint32_t id)
{
	const struct rig_part *a = &g_pool[id - RIG_LO];
	uint32_t o;

	if (!a->have) return -1;
	for (o = RIG_LO; o <= RIG_HI; o++) {
		const struct rig_part *b = &g_pool[o - RIG_LO];
		if (o == id || !b->have || b->nvert != a->nvert) continue;
		if (a->mirror == b->self) return (int)o;
	}
	return -1;
}

static void rig_world(uint32_t id, const float *at, float *lo, float *hi)
{
	const struct rig_part *p = &g_pool[id - RIG_LO];
	int a;

	for (a = 0; a < 3; a++) { lo[a] = p->lo[a] + at[a]; hi[a] = p->hi[a] + at[a]; }
}

/* Place a part on a node, choosing between it and its mirror by which way
 * round touches the part already on the parent node. */
static void rig_place_on(uint32_t id, int node, const uint8_t *used_in, uint8_t *used)
{
	int twin = rig_twin(id);
	float at[3], lo[3], hi[3];
	uint32_t pick = id;
	int parent = g_rig.parent[node];

	at[0] = g_rig.nx[node]; at[1] = g_rig.ny[node]; at[2] = g_rig.nz[node];

	if (twin >= 0 && !used[twin - RIG_LO]) {
		if (used[id - RIG_LO]) {
			pick = (uint32_t)twin;
		} else if (parent >= 0 && parent < MESH_NODES && g_pboxset[parent]) {
			float alo[3], ahi[3], g1, o1, g2, o2;
			rig_world(id, at, alo, ahi);
			rig_joins(alo, ahi, &g_pbox[parent][0], &g_pbox[parent][3], &g1, &o1);
			rig_world((uint32_t)twin, at, alo, ahi);
			rig_joins(alo, ahi, &g_pbox[parent][0], &g_pbox[parent][3], &g2, &o2);
			if (g2 < g1 || (g2 == g1 && o2 < o1)) pick = (uint32_t)twin;
		}
	}
	if (!g_pool[pick - RIG_LO].have) return;

	rig_world(pick, at, lo, hi);
	memcpy(&g_pbox[node][0], lo, sizeof lo);
	memcpy(&g_pbox[node][3], hi, sizeof hi);
	g_pboxset[node] = 1;
	used[pick - RIG_LO] = 1;

	if (rig_load(pick)) rig_add(&g_rig, &g_part, at);
	if (g_nplaced < 16) {
		g_placed[g_nplaced].node = node;
		g_placed[g_nplaced].id = pick;
		memcpy(g_placed[g_nplaced].at, at, sizeof at);
		g_nplaced++;
	}
	(void)used_in;
}

/* Build a whole mech on skeleton `skel`. Returns how many parts went on. */
static int rig_assemble(uint32_t skel)
{
	uint8_t used[RIG_PARTS];
	float kid[MESH_NODES][3];
	uint8_t haskid[MESH_NODES];
	uint32_t len;
	int node, legs_lo = 0;

	memset(&g_rig, 0, sizeof g_rig);
	memset(used, 0, sizeof used);
	memset(haskid, 0, sizeof haskid);
	memset(g_pboxset, 0, sizeof g_pboxset);
	g_nplaced = 0;

	len = mesh_find(g_mesh_base, 0x200000u, skel, g_meshbuf, sizeof g_meshbuf);
	if (!len) return 0;
	{
		static struct mesh rig;
		mesh_run(&rig, g_meshbuf, len);
		if (!rig.nnode) return 0;
		/* Keep the skeleton's pose; the assembly's own geometry starts empty. */
		memcpy(g_rig.nx, rig.nx, sizeof rig.nx);
		memcpy(g_rig.ny, rig.ny, sizeof rig.ny);
		memcpy(g_rig.nz, rig.nz, sizeof rig.nz);
		memcpy(g_rig.parent, rig.parent, sizeof rig.parent);
		memcpy(g_rig.ox, rig.ox, sizeof rig.ox);
		memcpy(g_rig.oy, rig.oy, sizeof rig.oy);
		memcpy(g_rig.oz, rig.oz, sizeof rig.oz);
		memcpy(g_rig.slot, rig.slot, sizeof rig.slot);
		memcpy(g_rig.nset, rig.nset, sizeof rig.nset);
		g_rig.nnode = rig.nnode;
		for (node = 0; node < MESH_NODES; node++) {
			int par;
			if (!rig.nset[node]) continue;
			par = rig.parent[node];
			if (par < 0 || par >= MESH_NODES || haskid[par]) continue;
			kid[par][0] = rig.ox[node];
			kid[par][1] = rig.oy[node];
			kid[par][2] = rig.oz[node];
			haskid[par] = 1;
		}
	}

	rig_summarise();

	/* The torso always hangs on node 2: on a chassis with no shoulder nodes
	 * there is no child offset to match against, and where there is one,
	 * several parts contain it and the smallest is not the torso. */
	if (skel + 10 >= RIG_LO && skel + 10 <= RIG_HI && g_pool[skel + 10 - RIG_LO].have)
		rig_place_on(skel + 10, 2, used, used);

	for (node = 0; node < MESH_NODES; node++) {
		uint32_t id, best = 0;
		float bestvol = 1e30f;

		if (node == 2 || !g_rig.nset[node] || !haskid[node]) continue;
		for (id = RIG_LO; id <= RIG_HI; id++) {
			struct rig_part *p = &g_pool[id - RIG_LO];
			float v;
			if (!p->have || used[id - RIG_LO]) continue;
			if (!rig_inside(p, kid[node])) continue;
			v = rig_volume(p);
			if (v < bestvol) { bestvol = v; best = id; }
		}
		if (best) rig_place_on(best, node, used, used);
	}

	/* Feet. The leg parts all came out of one contiguous block of seven ids;
	 * whatever of that block is still unused is the pair of feet. A foot node
	 * has nothing below it, so there is no offset to match. */
	{
		int i;
		for (i = 0; i < g_nplaced; i++)
			if (g_placed[i].node != 2 &&
			    (!legs_lo || (int)g_placed[i].id < legs_lo))
				legs_lo = (int)g_placed[i].id;
	}
	if (legs_lo) {
		for (node = 0; node < MESH_NODES; node++) {
			uint32_t id, best = 0;
			float bestvol = 1e30f;

			if (node == 2 || !g_rig.nset[node] || haskid[node]) continue;
			for (id = (uint32_t)legs_lo; id < (uint32_t)legs_lo + 7 && id <= RIG_HI; id++) {
				struct rig_part *p = &g_pool[id - RIG_LO];
				float v;
				if (!p->have || used[id - RIG_LO]) continue;
				v = rig_volume(p);
				if (v < bestvol) { bestvol = v; best = id; }
			}
			if (best) rig_place_on(best, node, used, used);
		}
	}
	return g_nplaced;
}

/* Every chassis assembled, to sit beside tools/render.py --mechs. The two
 * are separate ports of one set of placement rules and have to agree. */
static void rig_all(void)
{
	uint32_t skel;
	int whole = 0, parts = 0;
	long polys = 0;

	for (skel = 451; skel <= 456; skel++) {
		int n = rig_assemble(skel);
		if (!n) continue;
		parts += n;
		polys += g_rig.npoly;
		whole += n >= 8;
	}
	printf("\nchassis assembled whole in C: %d\n", whole);
	printf("parts placed in C           : %d\n", parts);
	printf("mech polygons in C          : %ld\n", polys);
}


/* ---------------------------------------------------------------- scenes */

static struct scene g_scene;
static const char *g_scenefile;
static const char *g_sceneout;
static float g_sceneturn = 0.7f, g_scenepitch = -0.28f, g_scenezoom = 0.9f;
static int g_scenedrop = -1;
static struct mesh g_kindmesh[SCENE_KINDS];
static uint8_t g_kindok[SCENE_KINDS];

/* Decode each distinct model a map uses, once. A scenario places the same
 * handful of resources hundreds of times, so this is a small cache rather than
 * a mesh per object. */
static int scene_prepare(void)
{
	int i, ok = 0;

	for (i = 0; i < g_scene.nkind; i++) {
		uint32_t len = mesh_find(g_mesh_base, 0x200000u, (uint32_t)g_scene.kind[i],
					 g_meshbuf, sizeof g_meshbuf);
		if (!len) continue;
		mesh_best(&g_kindmesh[i], g_meshbuf, len);
		g_kindok[i] = g_kindmesh[i].npoly > 0;
		ok += g_kindok[i];
	}
	return ok;
}

static int scene_kind(int model)
{
	int i;

	for (i = 0; i < g_scene.nkind; i++)
		if (g_scene.kind[i] == model) return i;
	return -1;
}

static struct raster g_sceneframe;

/* Draw the whole map. Each object carries its own position, heading and scale,
 * so one decoded model is drawn many times - which is what the display list
 * does too, and why the rasteriser takes a placement rather than a merged
 * mesh. */
static int scene_draw_cam(const struct ras_cam *camin, float floor)
{
	int i, drawn = 0;

	ras_background(&g_sceneframe, (int)(RAS_H * 0.52f));
	for (i = 0; i < g_scene.n; i++) {
		int k = scene_kind(g_scene.obj[i].model);
		if (k < 0 || !g_kindok[k]) continue;
		drawn += ras_draw_at(&g_sceneframe, &g_kindmesh[k], camin,
				     &g_scene.obj[i].at, floor, 0);
	}
	return drawn;
}

static int scene_draw(float turn, float pitch, float zoom)
{
	struct ras_cam cam;
	float floor;
	int i, drawn = 0;

	{
		/* Pad the frame by the biggest model the map uses, at its
		 * largest scale, so nothing at the edge is cut and a one-object
		 * scene still has somewhere to stand. */
		float pad = 0.0f;
		int i;
		for (i = 0; i < g_scene.n; i++) {
			int k = scene_kind(g_scene.obj[i].model);
			float r;
			if (k < 0 || !g_kindok[k]) continue;
			r = g_kindmesh[k].box[6] * g_scene.obj[i].at.scale;
			if (r > pad) pad = r;
		}
		scene_frame(&g_scene, &cam, &floor, pad);
	}
	cam.turn = turn;
	cam.pitch = pitch;
	cam.dist *= zoom;
	ras_background(&g_sceneframe, (int)(RAS_H * 0.52f));
	for (i = 0; i < g_scene.n; i++) {
		int k = scene_kind(g_scene.obj[i].model);
		if (k < 0 || !g_kindok[k]) continue;
		drawn += ras_draw_at(&g_sceneframe, &g_kindmesh[k], &cam,
				     &g_scene.obj[i].at, floor, 0);
	}
	return drawn;
}

static void scene_report(void)
{
	int i, drew;

	if (!scene_load(&g_scene, g_scenefile)) {
		printf("\ncannot read scenario %s\n", g_scenefile);
		return;
	}
	drew = scene_prepare();
	printf("\nscenario %s\n", g_scenefile);
	printf("scenario objects placed  : %d\n", g_scene.n);
	printf("scenario models used     : %d\n", g_scene.nkind);
	printf("scenario models decoded  : %d\n", drew);
	printf("  models used:");
	for (i = 0; i < g_scene.nkind; i++)
		printf(" %d%s", g_scene.kind[i], g_kindok[i] ? "" : "(no geometry)");
	printf("\n");

	printf("scenario drop points     : %d\n", g_scene.ndrop);

	if (g_sceneout) {
		int poly;
		if (g_scenedrop >= 0) {
			struct ras_cam cam;
			float floor;
			scene_stand(&g_scene, g_scenedrop, &cam, &floor);
			poly = scene_draw_cam(&cam, floor);
		} else {
			poly = scene_draw(g_sceneturn, g_scenepitch, g_scenezoom);
		}
		FILE *f = fopen(g_sceneout, "wb");
		if (f) {
			fwrite(g_sceneframe.px, 1, sizeof g_sceneframe.px, f);
			fclose(f);
			printf("  %s: %dx%d, %d polygons drawn\n",
			       g_sceneout, RAS_W, RAS_H, poly);
		}
	}
}

/* What the pod put in a frame, kept so it can be drawn afterwards: the draw
 * object's camera and every type 3 record. A type 3 is a whole model placed
 * in the world - the viewer's own, and each Mech the world pass lets through
 * the culler - so a frame is fully described, for our purposes, by these. */
#define FRAME_OBJS 1024
#define FRAME_POSES 64
#define FRAME_HUD 64
#define FRAME_LINES 1024
#define FRAME_SPOTS 16
#define HUD_FILL 0xFFFFFFFFu
#define MECH_SLOTS 15
#define MECH_POSE 94			/* record word of slot 1's transform */
struct pod_frame {
	int have_cam, seq;
	float focal;			/* the camera record's +0x38: 240 / tan(half the field) */
	float fog[2];			/* its words 25 and 26: the haze's start and end - the
					 * welcome's +0x44 and +0x48 (the console's 50 and 450) */
	int other_title;		/* the pod is Red Planet / Martian Football: [0x021B74B2] counted a racer */
	float cam[12];			/* 3x3 rotation, then the eye, display-list axes */
	int n;
	struct { uint32_t entity, model, arms, nvar, var[MESH_VARMAX]; int pose, ground; float rot[9], at[3], scale, stretch; } obj[FRAME_OBJS];
	/* A Mech's record carries fifteen instance transforms from word 94, a
	 * 3x3 and a translation each, one per skeleton slot: the pose. */
	int npose;
	float pose[FRAME_POSES][MECH_SLOTS][12];
	/* The head-up display: each $240 in an item stream, with the screen
	 * position the $100 before it set. */
	int nhud;
	uint8_t fill[3];		/* the $160 colour as the list ended */
	uint32_t clock;			/* the pod's clock as the list began, hundredths */
	struct { int x, y; uint32_t id; uint8_t rgb[3]; } hud[FRAME_HUD];	/* id HUD_FILL: a fill */
	/* $100 x y, then $1A0 x y: a line from one to the other in the $160
	 * colour, over the world - Red Planet's dust and streaks. */
	int nline;
	struct { int16_t x0, y0, x1, y1; uint8_t rgb[3]; } line[FRAME_LINES];
	uint32_t sky;			/* the scene's $2C0: the sky's resource id */
	/* The environment's colours: the $2C0 item's first triple is the
	 * ground, and the draw object's words 27-29 the light - environment
	 * record +0x20, (0.5, 0.6, 0.7) by day, a dark red at dusk, a dark blue
	 * at night. */
	int have_ground, have_light;
	float ground[3], light[3];
	/* Type 5 records: lights. Kind 3 is a Mech's searchlight - colour,
	 * direction, position, then the ranges and the cone's cosines. */
	int nspot;
	struct ras_spot spot[FRAME_SPOTS];
	/* Kind 1, the sun: toward it, from its record's direction. Red
	 * Planet's tracks each place theirs; 3.0 keeps RAS_LIGHT. */
	int have_sun;
	float sun[3];
};
static struct pod_frame g_frame_cur, g_frame_last;
static int g_interp;		/* [view] interpolate: draw between the pod's frames */

/* A frame part of the way (t, 0..1) from a to b: b's, with the eye and each
 * thing both have moved and turned that much from where a had it. 0 when the
 * view jumped (a racer put back, a new scene): b alone then. */
static int frame_blend(struct pod_frame *out, const struct pod_frame *a, const struct pod_frame *b, float t)
{
	int i, j, k;
	float dx = b->cam[9] - a->cam[9], dy = b->cam[10] - a->cam[10], dz = b->cam[11] - a->cam[11];
	if (dx * dx + dy * dy + dz * dz > 60.0f * 60.0f || a->other_title != b->other_title)
		return 0;
	*out = *b;
	for (k = 0; k < 12; k++)
		out->cam[k] = a->cam[k] + (b->cam[k] - a->cam[k]) * t;
	for (i = 0; i < b->n; i++) {
		uint32_t e = b->obj[i].entity;
		/* The same thing in a: usually at the same place in the list. */
		j = i < a->n && a->obj[i].entity == e ? i : -1;
		for (k = 0; j < 0 && k < a->n; k++)
			if (a->obj[k].entity == e && a->obj[k].model == b->obj[i].model) j = k;
		if (j < 0 || a->obj[j].model != b->obj[i].model) continue;
		dx = b->obj[i].at[0] - a->obj[j].at[0];
		dy = b->obj[i].at[1] - a->obj[j].at[1];
		dz = b->obj[i].at[2] - a->obj[j].at[2];
		if (dx * dx + dy * dy + dz * dz > 60.0f * 60.0f) continue;
		for (k = 0; k < 3; k++)
			out->obj[i].at[k] = a->obj[j].at[k] + (b->obj[i].at[k] - a->obj[j].at[k]) * t;
		for (k = 0; k < 9; k++)
			out->obj[i].rot[k] = a->obj[j].rot[k] + (b->obj[i].rot[k] - a->obj[j].rot[k]) * t;
		if (b->other_title && a->obj[j].pose >= 0 && b->obj[i].pose >= 0) {	/* (a door's leaves) */
			const float *pa = a->pose[a->obj[j].pose][0], *pb = b->pose[b->obj[i].pose][0];
			float *po = out->pose[b->obj[i].pose][0];
			for (k = 0; k < MECH_SLOTS * 12; k++)
				po[k] = pa[k] + (pb[k] - pa[k]) * t;
		}
	}
	return 1;
}
static int g_frame_keep;		/* g_frame_cur placed a model: keep it as g_frame_last */
static struct pod_frame g_frame_latest;	/* the last complete list, placed or not */
static int g_capture;		/* walk every list, for the live view */
static int g_frames_walked;
static int g_frame_at;		/* --frame-at: the list to draw, not the last */
static const char *g_frameout;

/* Every model a frame names, decoded once. A skeleton goes through the rig
 * assembler and comes out a whole mech; anything else is one model; a model
 * with no geometry is remembered as such so it is not decoded again. */
#define MCACHE 128
static struct { uint32_t id; struct mesh *m; } g_mcache[MCACHE];
static int g_mcache_n;

/* The arms. A Mech's own record in the display list carries, from word 31,
 * the variables its models' predicates test, and two models read them: 516
 * draws the right arm, 501 + (var 4 - 1), unless var 44 - the Right Arm's
 * sub-part, its intact value - is zero, and 517 the left, 511 + (var 6 - 1)
 * on var 46. Vars 4 and 6 are the vehicle record's +0x2C and +0x2E, one to
 * five; five decodes to nothing, which is a chassis with no arm. Each hangs
 * where 516/517's own $040 puts it, (+-1.38, 1.80, -1.50) from the Mech's
 * root, through an instance transform that is identity at rest.
 * RENDERING.md, *The arms*. */
#define MECH_VARS 33			/* record word of var 0: the walker prints it as word 31 */

static uint32_t dl_word(uint32_t ti_byte_addr, uint32_t i);

/* --mech-dump FILE: every Mech's record in every list, one line each - the
 * list number, then the record's words in hex - for finding what moves when
 * a Mech turns, walks or aims. A %d in FILE becomes the pod's node. */
static const char *g_mechdump_path;
static int g_netnode;			/* defined with --net's state below */
static void view_share(const uint8_t *px);	/* --share-view, below */
static FILE *g_mechdump;

static void mech_dump(uint32_t ti_byte_addr, uint32_t at, uint32_t len)
{
	uint32_t k;

	if (!g_mechdump) {
		char path[512];
		snprintf(path, sizeof path, g_mechdump_path, g_netnode);
		if (!(g_mechdump = fopen(path, "w"))) { g_mechdump_path = NULL; return; }
	}
	fprintf(g_mechdump, "%d", g_frames_walked);
	for (k = 2; k < len; k++) fprintf(g_mechdump, " %X", dl_word(ti_byte_addr, at + k));
	fputc('\n', g_mechdump);
}

static uint32_t mech_arms(uint32_t ti_byte_addr, uint32_t at, uint32_t len)
{
	uint32_t r, l;

	if (len <= MECH_VARS + 46) return 0;
	r = dl_word(ti_byte_addr, at + MECH_VARS + 4);
	l = dl_word(ti_byte_addr, at + MECH_VARS + 6);
	if (!dl_word(ti_byte_addr, at + MECH_VARS + 44) || r < 1 || r > 5) r = 0;
	if (!dl_word(ti_byte_addr, at + MECH_VARS + 46) || l < 1 || l > 5) l = 0;
	return r | l << 4;
}

/* One model, seen close and whole (MESH_NEAR), added at `at`. */
static void rig_near(uint32_t id, const float *at)
{
	uint32_t len = mesh_find(g_mesh_base, 0x200000u, id, g_meshbuf, sizeof g_meshbuf);

	if (!len) return;
	mesh_run_mode(&g_part, g_meshbuf, len, MESH_NEAR);
	rig_add(&g_rig, &g_part, at);
}

static void rig_arms(uint32_t arms)
{
	static const float root[3] = { 0, 0, 0 };
	static const float hang[2][3] = { { 1.38f, 1.80f, -1.50f }, { -1.38f, 1.80f, -1.50f } };
	int side;

	for (side = 0; side < 2; side++) {
		uint32_t v = (arms >> (side * 4)) & 15;
		if (!v) continue;
		rig_near(516 + side, root);		/* the shoulder: its own polygons */
		rig_near(500 + side * 10 + v, hang[side]);	/* the arm it chose */
	}
}

/* A Mech posed by its frame. Its parts are kept apart rather than welded
 * into one mesh, each with the node it hangs on, and every frame each node
 * is composed as its parent, then its offset, then its instance transform
 * from the record - the order $040 names them in. At rest the transforms
 * are identity and this is the same Mech model_mesh assembles. The arms
 * hang on two extra nodes off the root, through instances 5 and 3, which is
 * what 516 and 517 say. RENDERING.md, *The pose*. */
#define POSE_NODES (MESH_NODES + 2)
#define POSE_PARTS 24
#define POSE_RIGS 16
static struct pose_rig {
	uint32_t key;
	int n;
	int node[POSE_PARTS];
	struct mesh *m[POSE_PARTS];
	uint32_t pid[POSE_PARTS];	/* the resource, run again each frame for its vars */
	uint8_t nosub[POSE_PARTS];	/* 516/517: the arm they would draw is hung apart */
	int16_t parent[POSE_NODES];
	float o[POSE_NODES][3];
	uint8_t slot[POSE_NODES], set[POSE_NODES];
} g_pose_rig[POSE_RIGS];
static int g_pose_rigs;

static void pose_keep(struct pose_rig *pr, int node, const struct mesh *m, uint32_t id, int nosub)
{
	struct mesh *c;

	if (pr->n >= POSE_PARTS || !(c = malloc(sizeof *c))) return;
	memcpy(c, m, sizeof *c);
	pr->node[pr->n] = node;
	pr->pid[pr->n] = id;
	pr->nosub[pr->n] = (uint8_t)nosub;
	pr->m[pr->n++] = c;
}

static struct pose_rig *pose_rig(uint32_t id, uint32_t arms)
{
	static const float hang[2][3] = { { 1.38f, 1.80f, -1.50f }, { -1.38f, 1.80f, -1.50f } };
	uint32_t key = id | arms << 16;
	struct pose_rig *pr;
	int i, side;

	for (i = 0; i < g_pose_rigs; i++)
		if (g_pose_rig[i].key == key) return &g_pose_rig[i];
	if (g_pose_rigs >= POSE_RIGS) return NULL;
	pr = &g_pose_rig[g_pose_rigs++];
	memset(pr, 0, sizeof *pr);
	pr->key = key;
	rig_assemble(id);
	for (i = 0; i < MESH_NODES; i++) {
		pr->set[i] = g_rig.nset[i];
		pr->parent[i] = g_rig.parent[i];
		pr->o[i][0] = g_rig.ox[i]; pr->o[i][1] = g_rig.oy[i]; pr->o[i][2] = g_rig.oz[i];
		pr->slot[i] = g_rig.slot[i];
	}
	pr->set[0] = 1;
	for (i = 0; i < g_nplaced; i++)
		if (rig_load(g_placed[i].id)) pose_keep(pr, g_placed[i].node, &g_part, g_placed[i].id, 0);
	for (side = 0; side < 2; side++) {
		uint32_t v = (arms >> (side * 4)) & 15, len;
		int nd = MESH_NODES + side;
		if (!v) continue;
		pr->set[nd] = 1;
		pr->parent[nd] = 0;
		memcpy(pr->o[nd], hang[side], sizeof hang[side]);
		pr->slot[nd] = side ? 3 : 5;
		if ((len = mesh_find(g_mesh_base, 0x200000u, 516 + side, g_meshbuf, sizeof g_meshbuf))) {
			mesh_run_mode(&g_part, g_meshbuf, len, MESH_NEAR);
			pose_keep(pr, 0, &g_part, 516 + side, 1);
		}
		if ((len = mesh_find(g_mesh_base, 0x200000u, 500 + side * 10 + v, g_meshbuf, sizeof g_meshbuf))) {
			mesh_run_mode(&g_part, g_meshbuf, len, MESH_NEAR);
			pose_keep(pr, nd, &g_part, 500 + side * 10 + v, 0);
		}
	}
	return pr;
}

/* Node `nd`'s rotation r (3x3, rows) and position t, in model space. */
static void pose_node(const struct pose_rig *pr, const float (*inst)[12], int nd,
		      float *r, float *t, int depth)
{
	static const float id3[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
	float pr_r[9], pr_t[3], o[3];
	const float *k = NULL;
	int a, b;

	if (nd <= 0 || nd >= POSE_NODES || !pr->set[nd] || depth > 16) {
		memcpy(r, id3, sizeof id3);
		t[0] = t[1] = t[2] = 0;
		return;
	}
	pose_node(pr, inst, pr->parent[nd], pr_r, pr_t, depth + 1);
	if (pr->slot[nd] >= 1 && pr->slot[nd] <= MECH_SLOTS)
		k = inst[pr->slot[nd] - 1];
	for (a = 0; a < 3; a++)
		o[a] = pr->o[nd][a] + (k ? k[9 + a] : 0);
	/* The record stores each transform by columns, so k[b * 3 + a] is row a
	 * column b; transposed, composed onto the parent. RENDERING.md, *The pose*. */
	for (a = 0; a < 3; a++) {
		t[a] = pr_t[a] + pr_r[a * 3] * o[0] + pr_r[a * 3 + 1] * o[1] + pr_r[a * 3 + 2] * o[2];
		for (b = 0; b < 3; b++)
			r[a * 3 + b] = !k ? pr_r[a * 3 + b] :
				pr_r[a * 3] * k[b * 3] + pr_r[a * 3 + 1] * k[b * 3 + 1] + pr_r[a * 3 + 2] * k[b * 3 + 2];
	}
}

static const uint8_t *res_bytes(uint32_t id, uint32_t *bytes);

/* With `env`, each part is run again for this Mech - its paint scheme, the
 * locations it has lost, its distance - rather than drawn as first decoded. */
static const struct mesh *mech_posed(uint32_t id, uint32_t arms, const float (*inst)[12],
				     const struct mesh_env *env)
{
	static struct mesh out, part;
	struct pose_rig *pr = pose_rig(id, arms);
	int i;

	if (!pr) return NULL;
	memset(&out, 0, sizeof out);
	for (i = 0; i < pr->n; i++) {
		float r[9], t[3];
		const struct mesh *m = pr->m[i];
		uint32_t len;
		const uint8_t *data;
		pose_node(pr, inst, pr->node[i], r, t, 0);
		if (env && (data = res_bytes(pr->pid[i], &len)) != NULL) {
			struct mesh_env e = *env;
			if (pr->nosub[i]) e.find = NULL;
			mesh_eval(&part, data, len, &e);
			m = &part;
		}
		rig_add_xf(&out, m, r, t);
	}
	return &out;
}

static const struct mesh *model_mesh(uint32_t id, uint32_t arms)
{
	const struct mesh *src = NULL;
	struct mesh *m = NULL;
	uint32_t key = id | arms << 16;
	int i;

	for (i = 0; i < g_mcache_n; i++)
		if (g_mcache[i].id == key) return g_mcache[i].m;
	if (id >= 451 && id <= 456) {
		rig_assemble(id);
		rig_arms(arms);
		src = &g_rig;
	} else if (rig_load(id)) {
		src = &g_part;
	}
	if (src && (m = malloc(sizeof *m)) != NULL) memcpy(m, src, sizeof *m);
	if (g_mcache_n < MCACHE) {
		g_mcache[g_mcache_n].id = key;
		g_mcache[g_mcache_n].m = m;
		g_mcache_n++;
	}
	return m;
}

/* Draw a captured frame from the pod's own camera, in the display list's own
 * axes: (X, height, Z), where the map's Y is -Z. The camera's rows are its
 * right, up and forward, and every record's 3x3 is the same: its model's x,
 * y and z axes in the world. Measured, not assumed: a pod facing west (map
 * heading 270) has right (0, 0, 1), which is the map's -Y, and the Mech a
 * pod at heading 180 sees carries forward (0, 0, -1), the map's +Y. (This
 * drew the world through Y instead, for a while - every frame mirrored left
 * for right, which nothing in the view gave away until the radar did.) The viewer's own record, which sits at the eye, is skipped.
 * Joint angles are not applied: the stance is the rig's rest pose. Says what
 * it drew when `log` is set; returns the polygons drawn. */
/* Any resource by id, following an alias (a type 4 whose count is the
 * target's id) to what it names. Returns the length; *type is what was found. */
static uint32_t res_any(uint32_t want, uint8_t *out, uint32_t cap, uint32_t *type, int depth)
{
	uint32_t base = g_mesh_base, at = base;

	while (at + 16 <= base + 0x200000u && depth < 4) {
		uint32_t rid = mesh_be32(at), rtype = mesh_be32(at + 4);
		uint32_t flags = mesh_be32(at + 8), count = mesh_be32(at + 12);
		uint32_t inline_len = ((flags & 0xFF) & 0x10) ? 0 : count * 4, i;

		if (rid == 0xFFFFFFFFu) return 0;
		if (rid == want) {
			if (!inline_len) return res_any(count, out, cap, type, depth + 1);
			if (inline_len > cap) return 0;
			for (i = 0; i < inline_len; i++)
				out[i] = (uint8_t)m68k_read_memory_8(at + 16 + i);
			*type = rtype;
			return inline_len;
		}
		at += 16 + inline_len;
	}
	return 0;
}

/* A type 7 payload, unpacked the way the renderer's 0xFE0090F0 does it: a
 * longword of unpacked size, then blocks, each a 16-bit word (0 ends) and
 * commands - n >= 0 copies n literal bytes; 0x80-0xFE copies n & 0x7F bytes
 * from block start + a 16-bit offset; 0xFF reads a 16-bit count, 0 ending the
 * block. The renderer is little-endian and every longword was reversed on
 * upload, so the byte stream is each longword back to front. RENDERING.md,
 * *Images*. */
static uint32_t t7_unpack(const uint8_t *in, uint32_t inlen, uint8_t *out, uint32_t cap)
{
	uint32_t size = (uint32_t)in[0] << 24 | in[1] << 16 | in[2] << 8 | in[3];
	uint32_t at = 4, o = 0;
#define T7(i) in[((i) & ~3u) + 3 - ((i) & 3u)]

	if (size > cap) return 0;
	while (at + 2 <= inlen && o < size) {
		uint32_t start = o;
		if (!T7(at) && !T7(at + 1)) break;
		at += 2;
		for (;;) {
			int n;
			uint32_t off, k;
			if (at >= inlen) return o;
			n = (int8_t)T7(at); at++;
			if (n > 0) {
				for (k = 0; k < (uint32_t)n && at < inlen && o < size; k++, at++) out[o++] = T7(at);
				continue;
			}
			if (n == 0) return o;		/* malformed: a literal run of nothing */
			n &= 0xFF;
			if (n == 0xFF) {
				n = T7(at) | T7(at + 1) << 8; at += 2;
				if (!n) break;		/* next block */
			} else {
				n &= 0x7F;
			}
			off = T7(at) | T7(at + 1) << 8; at += 2;
			for (k = 0; k < (uint32_t)n && o < size && start + off + k < o; k++)
				out[o] = out[start + off + k], o++;
		}
	}
#undef T7
	return o;
}

/* An image resource, decoded once: a type 7 (header w, h, ?, a reference
 * row, all 16-bit little-endian, then 15-bit pixels) or a type 4 sprite
 * (w, h, hotspot x, y big-endian, then pixels). 0 is transparent. */
struct image { uint32_t id; int w, h, hx, hy; uint16_t *px; };
#define IMAGES 16
static struct image g_image[IMAGES];
static int g_images;

static const struct image *image_get(uint32_t id)
{
	static uint8_t raw[0x40000], big[0xE0000];
	struct image *im;
	uint32_t type = 0, len, n, i;
	const uint8_t *p;
	int le;

	for (i = 0; i < (uint32_t)g_images; i++)
		if (g_image[i].id == id) return g_image[i].px ? &g_image[i] : NULL;
	if (g_images >= IMAGES) return NULL;
	im = &g_image[g_images++];
	memset(im, 0, sizeof *im);
	im->id = id;
	len = res_any(id, raw, sizeof raw, &type, 0);
	if (type == 7) {
		len = t7_unpack(raw, len, big, sizeof big);
		p = big; le = 1;
	} else if (type == 4) {
		p = raw; le = 0;
	} else {
		return NULL;
	}
	if (len < 8) return NULL;
	if (le) {
		im->w = p[0] | p[1] << 8; im->h = p[2] | p[3] << 8;
		im->hx = 0; im->hy = p[6] | p[7] << 8;
	} else {
		im->w = p[0] << 8 | p[1]; im->h = p[2] << 8 | p[3];
		im->hx = p[4] << 8 | p[5]; im->hy = p[6] << 8 | p[7];
	}
	n = (uint32_t)(im->w * im->h);
	if (!n || 8 + n * 2 > len || !(im->px = malloc(n * 2))) return NULL;
	for (i = 0; i < n; i++)
		im->px[i] = le ? (uint16_t)(p[8 + i * 2] | p[9 + i * 2] << 8)
			       : (uint16_t)(p[8 + i * 2] << 8 | p[9 + i * 2]);
	return im;
}

static void px555(uint8_t *d, unsigned v)
{
	d[0] = (uint8_t)(((v >> 10) & 31) * 255 / 31);
	d[1] = (uint8_t)(((v >> 5) & 31) * 255 / 31);
	d[2] = (uint8_t)((v & 31) * 255 / 31);
}

/* The sky: the scene's image, its reference row on the horizon and wrapped
 * around the heading, one image pixel to a screen pixel. Above it, its top
 * row carries on; the rows below the horizon are its own ground and haze. */
static void sky_draw(struct raster *r, uint32_t id, float turn, int horizon)
{
	const struct image *im = image_get(id);
	int x, y, shift;
	unsigned top[3] = { 0, 0, 0 };
	uint8_t flat[3];

	if (!im) return;
	/* Above the image the sky carries on as its top row's average: the
	 * row itself is dithered, and repeated it streaks. */
	for (x = 0; x < im->w; x++) {
		unsigned v = im->px[x];
		top[0] += (v >> 10) & 31; top[1] += (v >> 5) & 31; top[2] += v & 31;
	}
	px555(flat, ((top[0] / im->w) << 10) | ((top[1] / im->w) << 5) | (top[2] / im->w));
	/* The image spans the full turn, so one wrap is 360 degrees: 9.3 pixels
	 * a degree for the 3360-wide panorama, against the view's 8 - whether the
	 * pod scrolled it at 8 and let it seam is not known (UNRESOLVED.md). */
	shift = -(int)(turn / 6.2831853f * (float)im->w);
	for (y = 0; y < RAS_H && y < horizon - im->hy + im->h; y++) {
		int sy = y - (horizon - im->hy);
		for (x = 0; x < RAS_W; x++) {
			int sx = ((x + shift) % im->w + im->w) % im->w;
			if (sy < 0) memcpy(&r->px[(y * RAS_W + x) * 3], flat, 3);
			else px555(&r->px[(y * RAS_W + x) * 3], im->px[sy * im->w + sx]);
		}
	}
	/* Below it, its last row fades into the ground over 24 rows rather
	 * than stopping at an edge. */
	for (y = horizon - im->hy + im->h; y >= 0 && y < RAS_H && y < horizon - im->hy + im->h + 24; y++) {
		float t = (float)(y - (horizon - im->hy + im->h)) / 24.0f;
		for (x = 0; x < RAS_W; x++) {
			int sx = ((x + shift) % im->w + im->w) % im->w, c;
			uint8_t edge[3], *p = &r->px[(y * RAS_W + x) * 3];
			px555(edge, im->px[(im->h - 1) * im->w + sx]);
			for (c = 0; c < 3; c++)
				p[c] = (uint8_t)(edge[c] + (p[c] - edge[c]) * t);
		}
	}
}

/* A HUD sprite is a type 4 resource that carries data: width, height and a
 * hotspot, 16 bits each, then 15-bit RGB pixels, 0 transparent. 72-79 are
 * the reticle's frames, 82 a planet, 83 a moon. Those with no data are
 * aliases onto a compressed type 7 - 70, the full-screen layer every frame
 * draws at (0, 0), is one - and are not drawn yet. RENDERING.md, *The HUD*. */
static void hud_sprite(struct raster *r, int x, int y, uint32_t id)
{
	const struct image *im = image_get(id);
	int i, j, ox, oy;

	if (!im) return;
	/* Every image is placed by its anchor: a sprite's hotspot, a type 7's
	 * reference row - the bay's is 360, half its 720, so (0, y) scrolls the
	 * view up the shaft as the Mech rises and the screen stays covered. */
	ox = x - im->hx;
	oy = y - im->hy;
	for (j = 0; j < im->h; j++)
		for (i = 0; i < im->w; i++) {
			int sx = ox + i, sy = oy + j;
			unsigned v = im->px[j * im->w + i];
			/* 0 is transparent, except in an image as wide as the screen. */
			if ((!v && im->w < RAS_W) || sx < 0 || sy < 0 || sx >= RAS_W || sy >= RAS_H) continue;
			px555(&r->px[(sy * RAS_W + sx) * 3], v);
		}
}

/* A model that blits images instead of drawing polygons - 80, the explosion;
 * 81, the planet and moon - run with its predicates evaluated rather than
 * walked both ways: the thing's own variables, and its distance from the eye.
 * `$560 a b n ids` draws image ids[var b] at vertex a (only ever 0, the
 * thing's own position). RENDERING.md, *Explosions*. */
static int fx_pred(const uint32_t *w, uint32_t n, uint32_t at, uint32_t end,
		   const uint32_t *var, float dist)
{
	float st[8];
	int sp = 0;

	while (at < end && at < n) {
		uint32_t op = w[at++];
		float a, b;
		if (op == 0x020 || op == 0x040 || op == 0x060 || op == 0x080 || op == 0x0A0) {
			uint32_t v = w[at++];
			if (sp >= 8) return 0;
			st[sp++] = op == 0x020 ? (float)(v < MESH_VARMAX ? var[v] : 0)
				 : op == 0x040 ? (float)v
				 : op == 0x060 ? 0.0f : dist;
			continue;
		}
		if (op == 0) break;
		if (op == 0x2A0) {			/* not */
			if (sp < 1) return 0;
			st[sp - 1] = st[sp - 1] == 0.0f;
			continue;
		}
		if (sp < 2) return 0;
		b = st[--sp]; a = st[sp - 1];
		st[sp - 1] = op == 0x200 ? a == b		/* equal */
			   : op == 0x220 ? a > b		/* greater */
			   : op == 0x260 ? a < b		/* less */
			   : op == 0x160 ? (float)((uint32_t)a & (uint32_t)b)
			   : 0.0f;
	}
	return sp > 0 && st[sp - 1] != 0.0f;
}

static int fx_draw(struct raster *r, const struct ras_cam *cam, uint32_t id,
		   const struct ras_place *place, const uint32_t *var, float dist)
{
	static uint32_t w[2048];
	static uint8_t buf[8192];
	uint32_t len = mesh_find(g_mesh_base, 0x200000u, id, buf, sizeof buf), n, at, i;
	int guard = 0, drawn = 0;

	if (!len) return 0;
	n = len / 4;
	for (i = 0; i < n; i++)
		w[i] = (uint32_t)buf[i * 4] << 24 | buf[i * 4 + 1] << 16 | buf[i * 4 + 2] << 8 | buf[i * 4 + 3];
	at = MESH_STREAM;
	while (at < n && guard++ < 256) {
		uint32_t op = w[at++];
		if (op == 0x000) break;
		if (op == 0x320 || op == 0x360) {
			int bad = 0;
			uint32_t end = mesh_predicate(w, n, at, &bad);
			if (bad || end >= n) break;
			at = fx_pred(w, n, at, end, var, dist) ? mesh_target(w[end]) : end + 1;
			continue;
		}
		if (op == 0x2C0) { at = mesh_target(w[at]); continue; }
		if (op == 0x0A0) { at += 4; continue; }
		if ((op == 0x560 || op == 0x580) && at + 3 <= n) {
			uint32_t b = w[at + 1], cnt = w[at + 2], pick = b < MESH_VARMAX ? var[b] : 0;
			const struct image *im;
			float wpt[3], cp[3], sc[3];
			if (cnt && at + 3 + cnt <= n) {
				if (pick >= cnt) pick = cnt - 1;
				im = image_get(w[at + 3 + pick]);
				ras_to_world(place, 0, 0, 0, wpt);
				ras_view(cam, wpt[0], wpt[1], wpt[2], cp);
				if (im && ras_project(cp, sc)) {
					int ax = (int)sc[0], ay = (int)sc[1], x, y;
					float zh = ax >= 0 && ay >= 0 && ax < RAS_W && ay < RAS_H ?
						   r->z[ay * RAS_W + ax] : 1e30f;
					/* Behind something nearer at its own spot: hidden. */
					if (cp[2] <= zh + 1.0f)
						for (y = 0; y < im->h; y++)
							for (x = 0; x < im->w; x++) {
								int sx = ax - im->w / 2 + x, sy = ay - im->hy + y;
								unsigned v = im->px[y * im->w + x];
								if (!v || sx < 0 || sy < 0 || sx >= RAS_W || sy >= RAS_H) continue;
								px555(&r->px[(sy * RAS_W + sx) * 3], v);
							}
					drawn++;
				}
			}
			at += 3 + cnt;
			continue;
		}
		if (op == 0x020) { at++; continue; }
		{
			int k = mesh_fixed(op);
			if (k < 0) break;
			at += (uint32_t)k;
		}
	}
	return drawn;
}

/* A model's bytes, read out of emulator memory once and kept: the frame
 * runs every model it draws again each time, for its vars and distance. */
static const uint8_t *res_bytes(uint32_t id, uint32_t *bytes)
{
	static struct { uint32_t id, len; uint8_t *d; } c[512];
	static int n;
	uint32_t len;
	int i;

	for (i = 0; i < n; i++)
		if (c[i].id == id) { *bytes = c[i].len; return c[i].d; }
	if (n >= 512) return NULL;
	len = mesh_find(g_mesh_base, 0x200000u, id, g_meshbuf, sizeof g_meshbuf);
	c[n].id = id;
	c[n].len = len;
	c[n].d = len ? malloc(len) : NULL;
	if (c[n].d) memcpy(c[n].d, g_meshbuf, len);
	else c[n].len = 0;
	*bytes = c[n].len;
	return c[n++].d;
}

static float g_gamma;		/* battletech.ini [view] gamma; 0, the default, for straight */

#include "fx.h"

static const float DAY_LIGHT[3] = { 0.5f, 0.6f, 0.7f };	/* environment 0's light, +0x20 */

static int g_world_fill;	/* [view] world: draw the pod's placed scenery itself (Red Planet) */

/* The pod puts a piece of scenery in a frame only when it judges its part
 * of the track in view - late, now and then, 50 to 450 m ahead: pop-in.
 * Every piece it placed is in its thing table (0x021F99AC, 0x6B4 a slot):
 * class 3 at +0x02, its model +0x52, its place +0x26..+0x2E, its scale
 * +0x5E (drawn at 1, below), its heading +0x62 - the list's own transform is (x, z, -y) turned
 * by the heading (read from the two side by side). So a frame gets every
 * class 3 piece within the haze that the pod left out, drawn as if listed;
 * what lies behind a wall the depth buffer still hides. */
#define WORLD_TABLE 0x021F99ACu
#define WORLD_SLOT  0x6B4u
static float as_float(uint32_t v);
#define mem32(a) ((uint32_t)m68k_read_memory_32(a))
static const struct pod_frame *world_fill(const struct pod_frame *fr, float reach)
{
	static struct pod_frame aug;
	static uint8_t listed[1024];
	int i, k;
	float ex = fr->cam[9], ey = fr->cam[10], ez = fr->cam[11];

	if (!g_world_fill || !fr->other_title || !fr->have_cam || fr->n == 0) return fr;
	memset(listed, 0, sizeof listed);
	for (i = 0; i < fr->n; i++)
		if (fr->obj[i].entity < 1024) listed[fr->obj[i].entity] = 1;
	aug = *fr;
	/* The racers too (class 12, slots 1 to 15): the pod drops one from
	 * the list as near as 11 m - a racer vanished in front of you. Each
	 * one's last listed record (its model, its variables, its turn), put
	 * where the table has it now (+0x26..+0x2E, as a piece's) and turned
	 * by how its way has turned since: the table's way of keeping its
	 * heading is not a float, so the way is read from its moves. Not one
	 * never listed - your own, which is not in your view. */
	{
		static __typeof__(aug.obj[0]) last[16];
		static int have[16], seen[16];
		static float ref[16][2], yaw[16], yaw_at[16];
		for (k = 1; k < 16; k++) {
			uint32_t t = WORLD_TABLE + (uint32_t)k * WORLD_SLOT;
			float x, y, z, dx, dz, c, sn, dl;
			int j, r;
			if (mem32(t + 2) != 12) { have[k] = seen[k] = 0; continue; }
			x = as_float(mem32(t + 0x26)); y = as_float(mem32(t + 0x2A)); z = as_float(mem32(t + 0x2E));
			dx = x - ref[k][0]; dz = -y - ref[k][1];
			if (!seen[k] || dx * dx + dz * dz > 400.0f) {	/* (a jump: a restart) */
				ref[k][0] = x; ref[k][1] = -y; seen[k] = 1;
			} else if (dx * dx + dz * dz > 1.0f) {
				yaw[k] = atan2f(dx, dz); ref[k][0] = x; ref[k][1] = -y;
			}
			if (listed[k]) {
				for (i = 0; i < fr->n; i++)
					if (fr->obj[i].entity == (uint32_t)k) { last[k] = fr->obj[i]; have[k] = 1; yaw_at[k] = yaw[k]; }
				continue;
			}
			if (!have[k] || aug.n >= FRAME_OBJS) continue;
			if (!(sqrtf((x - ex) * (x - ex) + (z - ey) * (z - ey) + (-y - ez) * (-y - ez)) < reach)) continue;
			if ((x - ex) * (x - ex) + (-y - ez) * (-y - ez) < 36.0f) continue;
			j = aug.n++;
			if (getenv("BATTLEPOD_FILLLOG")) {	/* (which racers it put back, how far) */
				static unsigned told;
				if (++told % 60 == 1)
					printf("fill: racer %d at %.0f m (%u so far)\n", k,
					       sqrtf((x - ex) * (x - ex) + (z - ey) * (z - ey) + (-y - ez) * (-y - ez)), told);
			}
			aug.obj[j] = last[k];
			aug.obj[j].at[0] = x; aug.obj[j].at[1] = z; aug.obj[j].at[2] = -y;
			dl = yaw[k] - yaw_at[k]; c = cosf(dl); sn = sinf(dl);
			for (r = 0; r < 3; r++) {
				float vx = aug.obj[j].rot[r * 3], vz = aug.obj[j].rot[r * 3 + 2];
				aug.obj[j].rot[r * 3] = vx * c + vz * sn;
				aug.obj[j].rot[r * 3 + 2] = vz * c - vx * sn;
			}
		}
	}
	for (k = 1; k < 1000 && aug.n < FRAME_OBJS; k++) {
		uint32_t t = WORLD_TABLE + (uint32_t)k * WORLD_SLOT;
		float x, y, z, d, h, sc, c, sn;
		int j;
		if (listed[k] || mem32(t + 2) != 3) continue;
		x = as_float(mem32(t + 0x26)); y = as_float(mem32(t + 0x2A)); z = as_float(mem32(t + 0x2E));
		/* (Drawn at scale 1, as a listed piece is: the list carries a
		 * scale, word 21, but the three pieces not at 1 - model 16, a roof
		 * slab, at 10 and 36 - would roof whole tracks at the walls' tops,
		 * through which Choices' own ramps rise.) */
		sc = 1.0f;
		d = sqrtf((x - ex) * (x - ex) + (z - ey) * (z - ey) + (-y - ez) * (-y - ez));
		if (!(d < reach)) continue;
		/* (not behind the eye: a section reaches 100 m from its middle) */
		if ((x - ex) * fr->cam[6] + (z - ey) * fr->cam[7] + (-y - ez) * fr->cam[8] < -110.0f) continue;
		h = as_float(mem32(t + 0x62)) * 0.017453293f;
		c = cosf(h); sn = sinf(h);
		j = aug.n++;
		memset(&aug.obj[j], 0, sizeof aug.obj[j]);
		aug.obj[j].entity = (uint32_t)k;
		aug.obj[j].model = mem32(t + 0x52);
		aug.obj[j].pose = -1;
		aug.obj[j].scale = sc;
		aug.obj[j].rot[0] = c;   aug.obj[j].rot[1] = 0; aug.obj[j].rot[2] = -sn;
		aug.obj[j].rot[3] = 0;   aug.obj[j].rot[4] = 1; aug.obj[j].rot[5] = 0;
		aug.obj[j].rot[6] = sn;  aug.obj[j].rot[7] = 0; aug.obj[j].rot[8] = c;
		aug.obj[j].at[0] = x; aug.obj[j].at[1] = z; aug.obj[j].at[2] = -y;
	}
	return &aug;
}

static int frame_draw(struct raster *r, const struct pod_frame *fr, int *models, int log)
{
	struct ras_cam cam;
	float fx, fy, fz, eye[3];
	int i, pass, poly = 0, no_world = 0;

	/* (the haze's end and a little: what lies past it is dust anyway) */
	fr = world_fill(fr, (fr->fog[1] > 100.0f && fr->fog[1] < 5000.0f ? fr->fog[1] : 1050.0f) + 120.0f);
	*models = 0;
	r->gamma = g_gamma;
	eye[0] = fr->cam[9]; eye[1] = fr->cam[10]; eye[2] = fr->cam[11];
	fx = fr->cam[6]; fy = fr->cam[7]; fz = fr->cam[8];
	memset(&cam, 0, sizeof cam);
	g_ras_focal = fr->focal > 100.0f && fr->focal < 2000.0f ? fr->focal : 0.0f;
	memcpy(cam.centre, eye, sizeof eye);
	cam.turn = atan2f(-fx, fz);
	cam.pitch = atan2f(fy, sqrtf(fx * fx + fz * fz));
	cam.dist = 0;
	if (log) {
		printf("list %d of %d walked; ", fr->seq, g_frames_walked);
		printf("eye (%.1f, %.1f, %.1f) height %.2f, turn %.1f deg, %d models\n",
		       eye[0], eye[2], 0.0f, eye[1], cam.turn * 57.29578f, fr->n);
		printf("  camera rows (%.3f %.3f %.3f) (%.3f %.3f %.3f) (%.3f %.3f %.3f)\n",
		       fr->cam[0], fr->cam[1], fr->cam[2], fr->cam[3], fr->cam[4], fr->cam[5],
		       fr->cam[6], fr->cam[7], fr->cam[8]);
	}

	{
		/* Where the horizon falls: a point far ahead at eye level, through
		 * the camera's pitch - not the middle of the screen, which only
		 * holds while the view is level. */
		float far[3], sc[3];
		int horizon = RAS_H / 2;
		far[0] = 0; far[1] = -sinf(cam.pitch) * 1e5f; far[2] = cosf(cam.pitch) * 1e5f;
		if (ras_project(far, sc) && sc[1] > -RAS_H && sc[1] < 2 * RAS_H) horizon = (int)sc[1];
		/* The sky is the renderer's state: a list without a $2C0 (the
		 * bay's) keeps the one it had. */
		static uint32_t sky;
		static float ground[3], light[3];
		static int have_ground, have_light;
		int c;
		if (fr->sky) sky = fr->sky;
		if (fr->have_ground) { memcpy(ground, fr->ground, sizeof ground); have_ground = 1; }
		if (fr->have_light) { memcpy(light, fr->light, sizeof light); have_light = 1; }
		r->have_ground = have_ground;
		for (c = 0; c < 3; c++)
			r->ground[c] = ras_level(r, ground[c]);
		/* The light, against day's (0.5, 0.6, 0.7): day draws as the models
		 * are coloured, dusk red and night blue. How dark the pod made
		 * them is not known; a quarter of day's light is kept, or night
		 * would be black but for the lamps. */
		r->tinted = have_light;
		r->world_light = 1;
		r->spot = fr->spot;
		r->nspot = fr->nspot;
		r->has_sun = fr->other_title && fr->have_sun;
		r->fog = 0;
		memcpy(r->sun, fr->sun, sizeof r->sun);
		for (c = 0; c < 3; c++) {
			float t = light[c] / DAY_LIGHT[c];
			if (t > 1.2f) t = 1.2f;
			r->tint[c] = 0.25f + 0.75f * t;
		}
		if (!fr->sky && !fr->other_title) {
			/* No scene item: the drop bay's lists. The pod draws no
			 * world then - only its HUD over the fill colour, black
			 * from the moment the bay's picture stops covering the
			 * screen, so the lift reads as a shaft all the way. */
			for (c = 0; c < RAS_W * RAS_H; c++) {
				memcpy(&r->px[c * 3], fr->fill, 3);
				r->z[c] = 1e30f;
			}
			no_world = 1;
		} else if (!fr->sky) {
			/* Red Planet's lists carry no scene item: the renderer is
			 * cleared to the fill colour (the list's first items, a
			 * HUD fill) and the world drawn over it. */
			uint8_t bg[3];
			memcpy(bg, fr->fill, 3);
			for (c = 0; c < fr->nhud; c++)
				if (fr->hud[c].id == HUD_FILL) { memcpy(bg, fr->hud[c].rgb, 3); break; }
			/* (No world in it - the descent, the pictures between: black,
			 * as the pod has it, not the Mars sky.) */
			if ((bg[0] | bg[1] | bg[2]) || fr->n == 0) {
				for (c = 0; c < RAS_W * RAS_H; c++) {	/* a flash */
					memcpy(&r->px[c * 3], bg, 3);
					r->z[c] = 1e30f;
				}
			} else {
				/* Cleared to black, then the list's $0E0 - which the
				 * 3.0 lists never carry - draws what lies beyond the
				 * track: open ground under a sky. Mars here, dusk-dark
				 * above and dusty at the horizon, over rust, with the
				 * same haze 3.0's ground has. Black left the open
				 * tracks hanging in nothing, every gap a missing wall. */
				static const uint8_t TOP[3] = { 0x1C, 0x10, 0x14 }, LOW[3] = { 0xC0, 0x78, 0x48 },
						     GND[3] = { 0x7C, 0x40, 0x24 };
				int yy, xx, k;
				/* The pod draws nothing past about 1050 m: a thing comes
				 * into view out of the horizon's dust, from 650 m. */
				r->fog = 1;
				r->fog_near = 650.0f;
				r->fog_far = 1050.0f;
				/* The board's own haze, when the list gives one that makes
				 * sense: from its start to its end (the console's 50 to
				 * 450 - a dusty Mars). A start at its end is a hard edge,
				 * not a haze: the end's last 40% fades then. */
				if (fr->fog[1] > 100.0f && fr->fog[1] < 5000.0f && fr->fog[0] >= 0.0f && fr->fog[0] <= fr->fog[1]) {
					r->fog_far = fr->fog[1];
					r->fog_near = fr->fog[1] - fr->fog[0] < 50.0f ? fr->fog[1] * 0.6f : fr->fog[0];
				}
				memcpy(r->fog_rgb, LOW, 3);
				/* Sky or ground by where each pixel looks - up or down in
				 * the world, through the camera's own turn (rows: its
				 * right, up and forward) - so a racer banked over sees the
				 * horizon banked with it. Level bands, by a pitch alone,
				 * showed sky down the side of a tilted view and under the
				 * track's edge: floor and walls that looked missing. */
				{
					const float *R = fr->cam;
					float fl = g_ras_focal > 1.0f ? g_ras_focal : (RAS_W / 2.0f) / tanf(0.95f / 2.0f);
					float upx = R[1] / fl, upy = R[4] / fl, upz = R[7];
					(void)horizon;
					for (yy = 0; yy < RAS_H; yy++) {
						float sy = (RAS_H / 2.0f - yy) / fl;
						for (xx = 0; xx < RAS_W; xx++) {
							float sx = (xx - RAS_W / 2.0f) / fl;
							float e = ((xx - RAS_W / 2.0f) * upx + (RAS_H / 2.0f - yy) * upy + upz) /
								  sqrtf(sx * sx + sy * sy + 1.0f);
							uint8_t col[3];
							float t;
							if (e >= 0.0f) {
								t = 1.0f - e / 0.6f;
								if (t < 0.0f) t = 0.0f;
								for (k = 0; k < 3; k++) col[k] = (uint8_t)(TOP[k] + (LOW[k] - TOP[k]) * t);
							} else {
								t = -e / 0.2f;
								if (t > 1.0f) t = 1.0f;
								for (k = 0; k < 3; k++) col[k] = (uint8_t)(LOW[k] + (GND[k] - LOW[k]) * t);
							}
							memcpy(&r->px[(yy * RAS_W + xx) * 3], col, 3);
							r->z[yy * RAS_W + xx] = 1e30f;
						}
					}
				}
			}
		} else {
			ras_background(r, horizon);
			if (sky) sky_draw(r, sky, cam.turn, horizon);
		}
	}
	/* Two passes: what lies on the ground (a type 4: shadows, pads, the
	 * gravel under a mesa) painted first in the list's order, then
	 * everything that stands, through the depth buffer. */
	for (pass = 0; pass < 2 && !no_world; pass++)
	for (i = 0; i < fr->n; i++) {
		static struct mesh evalm;
		struct ras_place at;
		const struct mesh *m = NULL;
		struct mesh_env env;
		uint32_t id = fr->obj[i].model, len;
		float dx = fr->obj[i].at[0] - eye[0], dz = fr->obj[i].at[2] - eye[2];
		float dy = fr->obj[i].at[1] - eye[1];
		const uint8_t *data;
		int n;

		if (fr->obj[i].ground != (pass == 0)) continue;
		/* Ground is seen from above: while the Mech rises out of its bay the
		 * eye is under the drop pad, and the pad faces away from it. */
		if (fr->obj[i].ground && eye[1] < fr->obj[i].at[1]) continue;
		/* The viewer's own Mech sits at the eye; and a missile (113)
		 * leaving it passes within a few metres and would fill the screen
		 * for a frame. Anything else at the eye is drawn: the drop shaft
		 * (58) is centred on it. */
		if ((id >= 451 && id <= 456 && dx * dx + dz * dz < 1.0f) ||
		    (id == 113 && dx * dx + dz * dz + dy * dy < 16.0f)) {
			if (log) printf("  entity %u model %u: at the eye, not drawn\n",
					fr->obj[i].entity, id);
			continue;
		}
		if (id == 80 || id == 81) {
			at.x = fr->obj[i].at[0]; at.y = fr->obj[i].at[2]; at.z = fr->obj[i].at[1];
			at.heading = 0; at.scale = 1.0f; at.stretch = 0; at.rot = NULL;
			n = fx_draw(r, &cam, id, &at, fr->obj[i].var, sqrtf(dx * dx + dz * dz + dy * dy));
			if (log) printf("  entity %u model %u at (%.1f, %.1f, %.1f): %d images\n",
					fr->obj[i].entity, id, at.x, -at.y, at.z, n);
			continue;
		}
		env.var = fr->obj[i].var;
		env.nvar = (int)fr->obj[i].nvar;
		env.dist = sqrtf(dx * dx + dz * dz + dy * dy);
		env.find = res_bytes;
		env.inst = NULL;
		env.ninst = 0;
		if (!(id >= 451 && id <= 456) && fr->obj[i].pose >= 0) {
			env.inst = fr->pose[fr->obj[i].pose];
			env.ninst = MECH_SLOTS;
		}
		if (id >= 451 && id <= 456 && fr->obj[i].pose >= 0) {
			m = mech_posed(id, fr->obj[i].arms, fr->pose[fr->obj[i].pose], &env);
			if (m && getenv("BATTLEPOD_MECHBOX")) {
				/* (where a Mech's body lies about its list position: its
				 * vertices through its rows, as ras_draw_at places them -
				 * for the pick shape; list up is -y) */
				static int told[8];
				const float *rr = fr->obj[i].rot;
				float lo = 1e9f, hi = -1e9f, side = 0;
				int k;
				for (k = 0; k < MESH_VERTS; k++) {
					float ly, lx, lz;
					if (!m->vset[k]) continue;
					lx = m->vx[k] * rr[0] + m->vy[k] * rr[3] + m->vz[k] * rr[6];
					ly = m->vx[k] * rr[1] + m->vy[k] * rr[4] + m->vz[k] * rr[7];
					lz = m->vx[k] * rr[2] + m->vy[k] * rr[5] + m->vz[k] * rr[8];
					if (ly < lo) lo = ly;
					if (ly > hi) hi = ly;
					if (sqrtf(lx * lx + lz * lz) > side) side = sqrtf(lx * lx + lz * lz);
				}
				if (told[id - 451]++ % 200 == 0)
					printf("mechbox model %u: list y %.1f .. %.1f from its position, %.1f across at most; at y %.1f\n",
					       id, lo, hi, side, fr->obj[i].at[1]), fflush(stdout);
			}
		} else if (id >= 451 && id <= 456) {
			m = model_mesh(id, fr->obj[i].arms);
		} else if ((data = res_bytes(id, &len)) != NULL) {
			mesh_eval(&evalm, data, len, &env);
			if (evalm.npoly || evalm.nmark) m = &evalm;
		}
		if (!m) {
			if (log) printf("  entity %u model %u: no geometry\n", fr->obj[i].entity, id);
			if (getenv("BATTLEPOD_GEOLOG")) {
				/* (BATTLEPOD_GEOLOG: what the list named that drew nothing -
				 * by model, how often and how near; printed as it grows) */
				static uint32_t gm[64], gn[64], told; static float gd[64]; static int ng;
				int k;
				for (k = 0; k < ng && gm[k] != id; k++) ;
				if (k == ng && ng < 64) { gm[ng] = id; gn[ng] = 0; gd[ng] = 1e9f; ng++; }
				if (k < 64) { gn[k]++; if (env.dist < gd[k]) gd[k] = env.dist; }
				if (++told % 2000 == 1) {
					printf("geolog:");
					for (k = 0; k < ng; k++) printf(" %u x%u (nearest %.0f m)", gm[k], gn[k], gd[k]);
					printf("\n");
					fflush(stdout);
				}
			}
			continue;
		}
		at.x = fr->obj[i].at[0];
		at.y = fr->obj[i].at[2];
		at.z = fr->obj[i].at[1];
		at.heading = 0;
		at.rot = fr->obj[i].rot;	/* rows: its x, y and z axes in the world */
		at.scale = fr->obj[i].scale > 0.0f ? fr->obj[i].scale : 1.0f;
		at.stretch = fr->obj[i].stretch;
		/* No shadow of our own: the pod sends one for each Mech, a type 4. */
		r->flat = pass == 0;
		{
			int bad0 = g_ras_bad;
			n = ras_draw_at(r, m, &cam, &at, 0.0f, 0);
			if (g_ras_bad != bad0 && getenv("BATTLEPOD_GEOLOG")) {
				/* (faces of it left out: corners its model never placed) */
				static uint32_t bm[64], bn[64], told; static int nb;
				int k;
				for (k = 0; k < nb && bm[k] != id; k++) ;
				if (k == nb && nb < 64) { bm[nb] = id; bn[nb] = 0; nb++; }
				if (k < 64) bn[k] += g_ras_bad - bad0;
				if (++told % 500 == 1) {
					printf("geolog faces lost:");
					for (k = 0; k < nb; k++) printf(" %u x%u", bm[k], bn[k]);
					printf("\n");
					fflush(stdout);
				}
			}
		}
		r->flat = 0;
		if (log) {
			int v;
			printf("  entity %u model %u at (%.1f, %.1f, %.1f): %d polygons",
			       fr->obj[i].entity, id, at.x, -at.y, at.z, n);
			if (m->nmark) printf(", %d marks", m->nmark);
			printf(" (%.0f m; vars", env.dist);
			for (v = 0; v < 4 && v < env.nvar; v++) printf(" %X", fr->obj[i].var[v]);
			printf(")\n");
		}
		poly += n;
		(*models)++;
	}
	if (g_fx_on && !no_world) shots_draw(r, &cam, fr->clock);
	for (i = 0; i < fr->nline && !no_world; i++) {
		/* The list's 2D lines, in screen pixels, over the world. */
		int x0 = fr->line[i].x0, y0 = fr->line[i].y0, x1 = fr->line[i].x1, y1 = fr->line[i].y1;
		int dx = abs(x1 - x0), dy = -abs(y1 - y0), sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, err = dx + dy, n = 0;
		while (n++ < 2000) {
			if (x0 >= 0 && x0 < RAS_W && y0 >= 0 && y0 < RAS_H)
				memcpy(&r->px[(y0 * RAS_W + x0) * 3], fr->line[i].rgb, 3);
			if (x0 == x1 && y0 == y1) break;
			{
				int e2 = 2 * err;
				if (e2 >= dy) { err += dy; x0 += sx; }
				if (e2 <= dx) { err += dx; y0 += sy; }
			}
		}
	}
	for (i = 0; i < fr->nhud; i++) {
		if (fr->hud[i].id == HUD_FILL && fr->other_title && !no_world)
			continue;		/* (the background, drawn first) */
		if (fr->hud[i].id == HUD_FILL) {
			int k;
			if (log) printf("  hud fill (%u, %u, %u)\n", fr->hud[i].rgb[0], fr->hud[i].rgb[1], fr->hud[i].rgb[2]);
			for (k = 0; k < RAS_W * RAS_H; k++) memcpy(&r->px[k * 3], fr->hud[i].rgb, 3);
			continue;
		}
		if (log) printf("  hud %u at (%d, %d)\n", fr->hud[i].id, fr->hud[i].x, fr->hud[i].y);
		hud_sprite(r, fr->hud[i].x, fr->hud[i].y, fr->hud[i].id);
	}
	return poly;
}

/* ------------------------------------------------------------ live windows */

/* The cockpit with its panel lit, in one process, while the firmware runs.
 *
 * Built only into `cockpit.exe`; `battlepod.exe` is the same source without
 * SDL, so the batch tool and the harness stay free of it. The windows draw the
 * same `struct rio_panel` the batch decoder fills, from the same byte stream
 * the firmware puts on DUART channel A - the emulator does not know it is
 * being watched, and the drawing does not know where the bytes came from.
 */
#ifdef BATTLEPOD_SDL

#include "paneldraw.h"

#define LIVE_EVERY 200000		/* instructions between pumps */

static int g_live;
static int g_mesh_ready;
static struct mesh *g_draw;
static SDL_Window *g_lw[NPANELS];
static SDL_Renderer *g_lr[NPANELS];
static SDL_Window *g_vw;
static SDL_Renderer *g_vr;
static SDL_Texture *g_vt;
static uint8_t *g_frames_buf;
static long g_frames_n;
static int g_view_w = 480, g_view_h = 360;
static int  g_keypad;			/* [keypad] enabled: the number keys are the keypad */
static int g_quit;

/* ---- the cockpit's settings
 *
 * battletech.ini, named by the environment's BATTLEPOD_INI - the launcher
 * writes it and every pod it starts inherits the name. Without it (or off
 * Windows) the cockpit is as it always was: windows where the system puts
 * them, the keyboard and a gamepad.
 *
 *   [view]      x, y, w, h        the main view's window (default 960x720)
 *               fullscreen = 1    borderless over the whole monitor x, y is on (or
 *                                 monitor = n, from 1, without them)
 *               smooth = 1        scale the 480x360 picture smoothly, not in blocks
 *               title             the window's name
 *               strip = 1         the panel's state in a strip under the picture:
 *                                 message line, engine, throttle, the weapons
 *   [panels]    show = 0          no lamp, display and bar-graph windows
 *   [lamps], [displays], [bargraphs]   x, y, w, h of each of those
 *   [joy]       a USB controller's axes and buttons (below)
 */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
static char g_ini[MAX_PATH];

static int ini_int(const char *sec, const char *key, int def)
{
	return g_ini[0] ? (int)GetPrivateProfileIntA(sec, key, def, g_ini) : def;
}

static void ini_str(const char *sec, const char *key, const char *def, char *out, int n)
{
	if (g_ini[0]) GetPrivateProfileStringA(sec, key, def, out, (DWORD)n, g_ini);
	else snprintf(out, (size_t)n, "%s", def);
}
#else
static int ini_int(const char *sec, const char *key, int def) { (void)sec; (void)key; return def; }
static void ini_str(const char *sec, const char *key, const char *def, char *out, int n)
{
	(void)sec; (void)key;
	snprintf(out, (size_t)n, "%s", def);
}
#endif

static void ini_open(void)
{
#ifdef _WIN32
	const char *p = getenv("BATTLEPOD_INI");
	if (p && *p && GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES) {
		snprintf(g_ini, sizeof g_ini, "%s", p);
		printf("settings: %s\n", g_ini);
	}
#endif
}

/* A window's place from [sec] x, y, w, h; what is not given stays as it was. */
static void ini_rect(const char *sec, int *x, int *y, int *w, int *h)
{
	*x = ini_int(sec, "x", *x);
	*y = ini_int(sec, "y", *y);
	*w = ini_int(sec, "w", *w);
	*h = ini_int(sec, "h", *h);
	if (*w < 64) *w = 64;
	if (*h < 48) *h = 48;
}

/* ---- a USB controller (Windows): a throttle lever, a stick, buttons
 *
 * Read through winmm's joystick API, as the launcher's Controls page reads
 * them, so what it learns is what this uses. In [joy] a controller is named
 * by its USB ids ("2E8A:1001"), part of its name ("Throttle") or number
 * ("#0"); an axis is X Y Z R U or V, "-" in front to reverse it; a button is
 * Bn (from 1) or HatUp, HatDown, HatLeft, HatRight:
 *
 *   throttle = Firestorm Throttle.X    the lever: closed at the low end (A0)
 *   stick_x = Firestorm Stick.X        the stick, centred: steers (A1/A2)
 *   fire1, fire2, fire3, fire_all, target, light, twist_left, twist_right,
 *   centre, view_up, view_down, zoom_in, zoom_out = CONTROLLER.Bn
 *   deadzone = 4 (percent), enabled = 0 for none
 *
 * The defaults are the cockpit boards of firmware/rp2040-controls. */
#ifdef _WIN32
#define JMAX 16
struct jref { char dev[48]; int what, neg, idx; };
static struct jdev {
	int ok;
	WORD vid, pid;
	char name[64];
	DWORD lo[6], hi[6];
	JOYINFOEX st;
} g_jd[JMAX];
enum { J_THROTTLE, J_STICK_X, J_STICK_Y, J_AXES };
static const char *const J_AXIS_KEY[J_AXES][2] = {
	{ "throttle", "Firestorm Throttle.X" }, { "stick_x", "Firestorm Stick.X" },
	{ "stick_y", "Firestorm Stick.Y" },
};
static const struct { const char *key, *def; uint8_t id1, id2, id3; } J_BTN[] = {
	{ "fire1", "Firestorm Stick.B1", 0xA5, 0, 0 },
	{ "fire2", "Firestorm Stick.B2", 0xA6, 0, 0 },
	{ "fire3", "Firestorm Stick.B3", 0xA7, 0, 0 },
	{ "fire_all", "", 0xA5, 0xA6, 0xA7 },
	{ "target", "Firestorm Stick.B4", 0x40, 0, 0 },
	{ "light", "Firestorm Throttle.B2", 0x20, 0, 0 },
	{ "twist_left", "Firestorm Stick.HatLeft", 0x51, 0, 0 },
	{ "twist_right", "Firestorm Stick.HatRight", 0x1C, 0, 0 },
	{ "centre", "Firestorm Throttle.B1", 0x28, 0, 0 },
	{ "view_up", "Firestorm Stick.HatUp", 0x24, 0, 0 },
	{ "view_down", "Firestorm Stick.HatDown", 0x2C, 0, 0 },
	{ "zoom_in", "", 0x3D, 0, 0 },
	{ "zoom_out", "", 0x43, 0, 0 },
	/* Red Planet's own (its racer's button switch, 0x02155090) */
	{ "reverse", "", 0xA8, 0, 0 },
	{ "view1", "", 0x53, 0, 0 },
	{ "view2", "", 0x3F, 0, 0 },
	{ "view3", "", 0x3E, 0, 0 },
};
#define J_NBTN ((int)(sizeof J_BTN / sizeof *J_BTN))
static struct jref g_jaxis[J_AXES], g_jbtn[J_NBTN];
static int g_jheld[J_NBTN];
static int g_joy_on = -1, g_joy_dead;

static void jref_parse(struct jref *r, const char *s)
{
	static const char *hats[] = { "hatup", "hatdown", "hatleft", "hatright" };
	const char *dot;
	int i;

	memset(r, 0, sizeof *r);
	r->idx = -1;
	while (*s == ' ') s++;
	if (*s == '-') { r->neg = 1; s++; }
	if (!*s || !_stricmp(s, "none") || !(dot = strrchr(s, '.'))) return;
	snprintf(r->dev, sizeof r->dev, "%.*s", (int)(dot - s), s);
	dot++;
	if (dot[0] && !dot[1] && strchr("XYZRUVxyzruv", dot[0]))
		r->what = (int)(strchr("XYZRUV", toupper((unsigned char)dot[0])) - "XYZRUV");
	else if ((dot[0] == 'B' || dot[0] == 'b') && atoi(dot + 1) >= 1 && atoi(dot + 1) <= 32)
		r->what = 100 + atoi(dot + 1);
	else {
		for (i = 0; i < 4; i++) if (!_stricmp(dot, hats[i])) r->what = 201 + i;
		if (!r->what) r->dev[0] = 0;
	}
}

static int jdev_find(const char *dev)
{
	unsigned v, p;
	int i, k;

	if (!dev[0]) return -1;
	if (dev[0] == '#') return (i = atoi(dev + 1)) >= 0 && i < JMAX && g_jd[i].ok ? i : -1;
	if (sscanf(dev, "%x:%x", &v, &p) == 2 && strlen(dev) == 9) {
		for (i = 0; i < JMAX; i++) if (g_jd[i].ok && g_jd[i].vid == v && g_jd[i].pid == p) return i;
		return -1;
	}
	for (i = 0; i < JMAX; i++) {
		char a[64], b[48];
		if (!g_jd[i].ok) continue;
		for (k = 0; g_jd[i].name[k] && k < 63; k++) a[k] = (char)tolower((unsigned char)g_jd[i].name[k]);
		a[k] = 0;
		for (k = 0; dev[k] && k < 47; k++) b[k] = (char)tolower((unsigned char)dev[k]);
		b[k] = 0;
		if (strstr(a, b)) return i;
	}
	return -1;
}

static void jdev_name(struct jdev *d, int id)
{
	static const char *base = "System\\CurrentControlSet\\Control\\MediaProperties\\PrivateProperties\\Joystick\\OEM\\";
	char key[200];
	DWORD n = sizeof d->name;
	HKEY h;

	snprintf(d->name, sizeof d->name, "controller %d", id);
	snprintf(key, sizeof key, "%sVID_%04X&PID_%04X", base, d->vid, d->pid);
	if (RegOpenKeyExA(HKEY_CURRENT_USER, key, 0, KEY_READ, &h) == ERROR_SUCCESS ||
	    RegOpenKeyExA(HKEY_LOCAL_MACHINE, key, 0, KEY_READ, &h) == ERROR_SUCCESS) {
		if (RegQueryValueExA(h, "OEMName", NULL, NULL, (BYTE *)d->name, &n) != ERROR_SUCCESS)
			snprintf(d->name, sizeof d->name, "controller %d", id);
		RegCloseKey(h);
	}
}

static void joy_scan(void)
{
	UINT n = joyGetNumDevs(), id;
	int a;

	for (id = 0; id < JMAX; id++) {
		struct jdev *d = &g_jd[id];
		JOYCAPSA c;
		JOYINFOEX st;
		int was = d->ok;

		memset(&st, 0, sizeof st);
		st.dwSize = sizeof st;
		st.dwFlags = JOY_RETURNALL;
		d->ok = id < n && joyGetDevCapsA(id, &c, sizeof c) == JOYERR_NOERROR &&
			joyGetPosEx(id, &st) == JOYERR_NOERROR;
		if (!d->ok) continue;
		if (!was || d->vid != c.wMid || d->pid != c.wPid) {
			d->vid = c.wMid;
			d->pid = c.wPid;
			jdev_name(d, (int)id);
			printf("joystick %u: %04X:%04X \"%s\"\n", id, d->vid, d->pid, d->name);
		}
		d->lo[0] = c.wXmin; d->hi[0] = c.wXmax; d->lo[1] = c.wYmin; d->hi[1] = c.wYmax;
		d->lo[2] = c.wZmin; d->hi[2] = c.wZmax; d->lo[3] = c.wRmin; d->hi[3] = c.wRmax;
		d->lo[4] = c.wUmin; d->hi[4] = c.wUmax; d->lo[5] = c.wVmin; d->hi[5] = c.wVmax;
	}
	for (a = 0; a < J_AXES; a++) g_jaxis[a].idx = jdev_find(g_jaxis[a].dev);
	for (a = 0; a < J_NBTN; a++) g_jbtn[a].idx = jdev_find(g_jbtn[a].dev);
}

/* An axis from 0 (its low end) to 1000; -1 if it is not there. */
static int joy_axis(const struct jref *r)
{
	const struct jdev *d;
	DWORD v, lo, hi;
	int x;

	if (r->idx < 0 || r->what > 5 || !(d = &g_jd[r->idx])->ok) return -1;
	v = (&d->st.dwXpos)[r->what];
	lo = d->lo[r->what];
	hi = d->hi[r->what];
	if (hi <= lo) return -1;
	x = v <= lo ? 0 : v >= hi ? 1000 : (int)((v - lo) * 1000.0 / (hi - lo));
	return r->neg ? 1000 - x : x;
}

static int joy_held(const struct jref *r)
{
	const struct jdev *d;
	DWORD pov;

	if (r->idx < 0 || !(d = &g_jd[r->idx])->ok) return 0;
	if (r->what > 100 && r->what <= 132) return (d->st.dwButtons >> (r->what - 101)) & 1;
	pov = d->st.dwPOV;
	if (r->what < 201 || pov > 35900) return 0;
	switch (r->what) {
	case 201: return pov >= 31500 || pov <= 4500;
	case 202: return pov >= 13500 && pov <= 22500;
	case 203: return pov >= 22500 && pov <= 31500;
	default:  return pov >= 4500 && pov <= 13500;
	}
}
#endif

/* [view] strip: the cockpit's panel in a band under the main view, for a PC
 * with no panel - the message line (8C-8E) and the readout (8F), the engine
 * status (90), the throttle as the keys or lever have it, and the first six
 * weapons: each one's display (80+k), its recycle bar, its count, and which
 * of the three trigger groups fire it (lamps 4k+1..4k+3, bright when in) -
 * and, on a network, a radar (below). */
#define STRIP_H 84
static int g_strip;

/* A radar for the strip. The pod's own radar was the secondary display's,
 * which is not here; but every pod broadcasts where its Mech is (0xEC:
 * thing at +0x08, then x, y, z, heading as floats), and those pass through
 * this cockpit's network link - its own going out, the others' coming in.
 * The strip draws them round this Mech, its heading up. */
#define RADAR_MAX 16
#define RADAR_RANGE 500.0f		/* metres to the edge: the centre's visibility range */
static struct blip { uint32_t thing; float x, y, h; Uint32 seen; } g_blips[RADAR_MAX], g_me;

static float be_float(const uint8_t *b)
{
	uint32_t u = ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
	float f;
	memcpy(&f, &u, 4);
	return f;
}

static void rmap_note(const uint8_t *p, uint32_t n);	/* src/radar.h */

static void radar_note(const uint8_t *p, uint32_t n, int mine)
{
	struct blip b;
	int i, free_at = -1;

	if (!mine && n && p[0] == 0xE4) rmap_note(p, n);
	if (n >= 0x24 && p[0] == 0xDD) {
		/* Red Planet's broadcast: the racer at +0x0C, x and y at +0x10,
		 * its velocity at +0x1C. The heading is the way it is going (0 is
		 * -Y, 90 is +X, as the Mechs'), and the last one while it stands. */
		float vx = be_float(p + 0x1C), vy = be_float(p + 0x20);
		b.thing = ((uint32_t)p[12] << 24) | ((uint32_t)p[13] << 16) | ((uint32_t)p[14] << 8) | p[15];
		b.x = be_float(p + 0x10);
		b.y = be_float(p + 0x14);
		b.h = g_me.thing == b.thing ? g_me.h : 0;
		for (i = 0; i < RADAR_MAX; i++)
			if (g_blips[i].seen && g_blips[i].thing == b.thing) b.h = g_blips[i].h;
		if (vx * vx + vy * vy > 0.25f) {
			b.h = atan2f(vx, -vy) * 57.29578f;
			if (b.h < 0) b.h += 360.0f;
		}
	} else if (n >= 0x24 && p[0] == 0xEC) {
		b.thing = ((uint32_t)p[8] << 24) | ((uint32_t)p[9] << 16) | ((uint32_t)p[10] << 8) | p[11];
		b.x = be_float(p + 0x0C);
		b.y = be_float(p + 0x10);
		b.h = be_float(p + 0x18);
	} else
		return;
	b.seen = SDL_GetTicks();
	/* A thing's low byte is the node that owns it; this pod's own Mech is
	 * the one with its node, whatever else it may send. */
	if (mine || (g_netnode && (b.thing & 0xFF) == (uint32_t)g_netnode)) {
		if (!g_netnode || (b.thing & 0xFF) == (uint32_t)g_netnode) g_me = b;
		return;
	}
	for (i = 0; i < RADAR_MAX; i++) {
		if (g_blips[i].seen && g_blips[i].thing == b.thing) { g_blips[i] = b; return; }
		if (free_at < 0 && (!g_blips[i].seen || b.seen - g_blips[i].seen > 5000)) free_at = i;
	}
	if (free_at >= 0) g_blips[free_at] = b;
}

static void draw_radar(SDL_Renderer *r, int cx, int cy, int rad)
{
	Uint32 now = SDL_GetTicks();
	float h = g_me.h * 3.14159265f / 180.0f, s = rad / RADAR_RANGE;
	int i, k;

	SDL_SetRenderDrawColor(r, 18, 40, 22, 255);
	for (k = 0; k < 2; k++) {			/* the range rings */
		SDL_Point pts[49];
		for (i = 0; i <= 48; i++) {
			float a = i * 6.2831853f / 48;
			pts[i].x = cx + (int)(rad * (k ? 0.5f : 1.0f) * cosf(a));
			pts[i].y = cy + (int)(rad * (k ? 0.5f : 1.0f) * sinf(a));
		}
		SDL_RenderDrawLines(r, pts, 49);
	}
	SDL_RenderDrawLine(r, cx - rad, cy, cx + rad, cy);
	SDL_RenderDrawLine(r, cx, cy - rad, cx, cy + rad);
	SDL_SetRenderDrawColor(r, 90, 255, 130, 255);	/* this Mech, heading up */
	SDL_RenderDrawLine(r, cx, cy - 4, cx - 3, cy + 3);
	SDL_RenderDrawLine(r, cx, cy - 4, cx + 3, cy + 3);
	if (!g_me.seen) return;
	for (i = 0; i < RADAR_MAX; i++) {
		const struct blip *b = &g_blips[i];
		float dx, dy, fwd, right, dist;
		SDL_Rect dot;
		if (!b->seen || now - b->seen > 3000 || b->thing == g_me.thing) continue;
		/* Heading h walks along (sin h, -cos h); right of it is (cos h, sin h). */
		dx = b->x - g_me.x;
		dy = b->y - g_me.y;
		fwd = dx * sinf(h) - dy * cosf(h);
		right = dx * cosf(h) + dy * sinf(h);
		dist = sqrtf(fwd * fwd + right * right);
		if (dist > RADAR_RANGE) { fwd *= RADAR_RANGE / dist; right *= RADAR_RANGE / dist; }
		dot.x = cx + (int)(right * s) - 2;
		dot.y = cy - (int)(fwd * s) - 2;
		dot.w = dot.h = 5;
		if (dist > RADAR_RANGE) SDL_SetRenderDrawColor(r, 140, 50, 30, 255);
		else SDL_SetRenderDrawColor(r, 255, 70, 40, 255);
		SDL_RenderFillRect(r, &dot);
	}
}

#include "radar.h"

static int g_live_throttle;		/* the keys' or the lever's throttle (below) */

static void draw_strip(SDL_Renderer *r, const struct rio_panel *p, int y0, int w)
{
	SDL_Rect band = { 0, y0, w, STRIP_H }, line = { 0, y0, w, 1 };
	char msg[25];
	int k, i;

	SDL_SetRenderDrawColor(r, 8, 9, 8, 255);
	SDL_RenderFillRect(r, &band);
	SDL_SetRenderDrawColor(r, 70, 72, 66, 255);
	SDL_RenderFillRect(r, &line);

	for (i = 0; i < 3; i++)
		snprintf(msg + i * 8, 9, "%-8.8s", p->text_set[0x8C + i] ? p->text[0x8C + i] : "");
	for (i = 0; i < 24; i++) if ((unsigned char)msg[i] < 0x20) msg[i] = ' ';
	SDL_SetRenderDrawColor(r, 255, 176, 60, 255);
	text(r, 6, y0 + 6, 1, msg, 24);
	if (p->field_set[0x8F]) text(r, 262, y0 + 6, 1, p->field[0x8F], 2);
	SDL_SetRenderDrawColor(r, 90, 255, 130, 255);
	if (p->text_set[0x90]) text(r, 300, y0 + 6, 1, p->text[0x90], 8);
	draw_radar(r, w - 42, y0 + 42, 38);

	{	/* the throttle */
		SDL_Rect frame = { 30, y0 + 19, 200, 7 }, fill = { 31, y0 + 20, 198 * g_live_throttle / 0x340, 5 };
		SDL_SetRenderDrawColor(r, 150, 152, 146, 255);
		text(r, 6, y0 + 19, 1, "THR", 3);
		SDL_RenderDrawRect(r, &frame);
		SDL_SetRenderDrawColor(r, 255, 106, 26, 255);
		SDL_RenderFillRect(r, &fill);
	}

	for (k = 0; k < 6; k++) {
		int x = 6 + k * 66, y = y0 + 36, seg, g, bars;
		if (!p->text_set[0x80 + k] || strspn(p->text[0x80 + k], " ") >= strlen(p->text[0x80 + k])) continue;
		SDL_SetRenderDrawColor(r, 235, 236, 230, 255);
		text(r, x, y, 1, p->text[0x80 + k], p->field_set[0x80 + k] ? 7 : 8);
		bars = p->bar_set[0x80 + k] ? p->bar[0x80 + k] : 0;
		if (bars > 8) bars = 8;
		for (seg = 0; seg < 8; seg++) {
			SDL_Rect s = { x + seg * 7, y + 12, 6, 6 };
			if (seg < bars) SDL_SetRenderDrawColor(r, 70, 220, 255, 255);
			else SDL_SetRenderDrawColor(r, 34, 36, 40, 255);
			SDL_RenderFillRect(r, &s);
		}
		if (p->field_set[0x80 + k]) {
			SDL_SetRenderDrawColor(r, 255, 176, 60, 255);
			text(r, x + 50, y, 1, p->field[0x80 + k], 2);
		}
		for (g = 1; g <= 3; g++) {
			int id = 4 * k + g, lit = p->lamp_set[id] && p->lamp[id] >= 2;
			SDL_Rect s = { x + (g - 1) * 14, y + 24, 12, 8 };
			if (lit) SDL_SetRenderDrawColor(r, 255, 106, 26, 255);
			else SDL_SetRenderDrawColor(r, 40, 30, 26, 255);
			SDL_RenderFillRect(r, &s);
			SDL_SetRenderDrawColor(r, lit ? 0 : 120, lit ? 0 : 100, lit ? 0 : 90, 255);
			{ char n[2] = { (char)('0' + g), 0 }; text(r, x + (g - 1) * 14 + 4, y + 25, 1, n, 1); }
		}
	}
}

#include "sound.h"

static int live_open(const char *frames)
{
	int i;

	ini_open();
	if (SDL_Init(SDL_INIT_VIDEO) != 0) {
		fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
		return 0;
	}
	snd_open();
	/* A gamepad is a convenience, not a need: no controller support, no pad. */
	if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) != 0)
		fprintf(stderr, "no gamepad support: %s\n", SDL_GetError());
	if (ini_int("view", "smooth", 0)) SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
	g_interp = ini_int("view", "interpolate", 1);
	g_world_fill = ini_int("view", "world", 1);
	{
		char gam[32];
		ini_str("view", "gamma", "0", gam, sizeof gam);
		g_gamma = (float)atof(gam);
	}
	g_fx_on = ini_int("view", "effects", 1);
	for (i = 0; i < NPANELS && ini_int("panels", "show", 1); i++) {
		static const char *const SEC[NPANELS] = { "lamps", "displays", "bargraphs" };
		int x = SDL_WINDOWPOS_UNDEFINED, y = SDL_WINDOWPOS_UNDEFINED, w = PANELS[i].w, h = PANELS[i].h;
		ini_rect(SEC[i], &x, &y, &w, &h);
		g_lw[i] = SDL_CreateWindow(PANELS[i].title, x, y, w, h, SDL_WINDOW_RESIZABLE);
		if (!g_lw[i]) { fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError()); return 0; }
		g_lr[i] = SDL_CreateRenderer(g_lw[i], -1, SDL_RENDERER_ACCELERATED);
		if (!g_lr[i]) g_lr[i] = SDL_CreateRenderer(g_lw[i], -1, 0);
		SDL_RenderSetLogicalSize(g_lr[i], PANELS[i].w, PANELS[i].h);
	}

	/* The main view is fed from a file of raw frames for now, because the
	 * rasteriser is still tools/render.py. When it is C in this process the
	 * texture stays and only the source changes. */
	if (frames) {
		FILE *f = fopen(frames, "rb");
		long n, one = (long)g_view_w * g_view_h * 3;
		if (!f) { fprintf(stderr, "cannot open %s\n", frames); return 1; }
		fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
		g_frames_n = one > 0 ? n / one : 0;
		if (g_frames_n > 0) {
			g_frames_buf = malloc((size_t)n);
			if (!g_frames_buf || fread(g_frames_buf, 1, (size_t)n, f) != (size_t)n) {
				free(g_frames_buf);
				g_frames_buf = NULL;
				g_frames_n = 0;
			}
		}
		fclose(f);
	}
	if (g_frames_n > 0 || g_mesh_id || g_rig_id || g_capture) {
		int x = SDL_WINDOWPOS_UNDEFINED, y = SDL_WINDOWPOS_UNDEFINED, w, h;
		g_strip = g_capture && ini_int("view", "strip", 0);
		g_keypad = ini_int("keypad", "enabled", 0);
		w = g_view_w * 2;
		h = (g_view_h + (g_strip ? STRIP_H : 0)) * 2;
		Uint32 fl = SDL_WINDOW_RESIZABLE;
		char title[96];
		ini_rect("view", &x, &y, &w, &h);
		ini_str("view", "title", "battlepod - main view", title, sizeof title);
		if (ini_int("view", "fullscreen", 0)) {
			/* Over the monitor that holds [view] x, y (the launcher puts
			 * them on the one chosen), else monitor = n, from 1. */
			if (ini_int("view", "x", -99999) == -99999) {
				int m = ini_int("view", "monitor", 1) - 1;
				if (m < 0 || m >= SDL_GetNumVideoDisplays()) m = 0;
				x = y = SDL_WINDOWPOS_CENTERED_DISPLAY(m);
			}
			fl = SDL_WINDOW_FULLSCREEN_DESKTOP;
		}
		g_vw = SDL_CreateWindow(title, x, y, w, h, fl);
		if (g_vw && g_capture) SDL_RaiseWindow(g_vw);	/* the keys go to the cockpit */
		g_vr = SDL_CreateRenderer(g_vw, -1, SDL_RENDERER_ACCELERATED);
		if (!g_vr) g_vr = SDL_CreateRenderer(g_vw, -1, 0);
		SDL_RenderSetLogicalSize(g_vr, g_view_w, g_view_h + (g_strip ? STRIP_H : 0));
		g_vt = SDL_CreateTexture(g_vr, SDL_PIXELFORMAT_RGB24,
					 SDL_TEXTUREACCESS_STREAMING, g_view_w, g_view_h);
	}
	if (g_capture) radar_open();		/* the secondary display's stand-in */
	if (g_rig_id) {
		rig_assemble(g_rig_id);
		g_draw = &g_rig;
		g_mesh_ready = g_rig.npoly > 0;
	} else if (g_mesh_id) {
		uint32_t len = mesh_find(g_mesh_base, 0x200000u, g_mesh_id,
					 g_meshbuf, sizeof g_meshbuf);
		if (len) {
			mesh_run(&g_mesh, g_meshbuf, len);
			g_draw = &g_mesh;
			g_mesh_ready = g_mesh.npoly > 0;
		}
		if (!g_mesh_ready)
			fprintf(stderr, "model %u has nothing to draw\n", g_mesh_id);
	}
	return 1;
}

/* --live-pod: the keyboard is the cockpit. Keys become the panel's own input
 * reports - C0 id value for an analog, B1/B0 id for a button - framed as the
 * Remote I/O board frames them and appended to what DUART channel A has left
 * to deliver.
 *
 *   W / S      throttle up / down, in eighths (analog A0, 0 to 0x340);
 *              X closes it
 *   A / D      stick left / right (A1 / A2); the first key also selects
 *              advanced mode and "stick turns" (buttons 33 and 31), in which
 *              the stick steers
 *   space      trigger group 1 (button A5); F and G groups 2 and 3 (A6,
 *              A7); Enter all three
 *   Q / E      twist the torso left / right (51 / 1C); C centres it (28)
 *   R / V      look up / down (24 / 2C)
 *   Z / +, -   zoom in / out (3D / 43)
 *   T          target select (button 40)
 *   L          searchlight (button 20)
 *   F1-F3      radar, map, damage display (00, 04, 08); F4 the contacts
 */

static int  g_live_throttle, g_live_moded;


static void live_report(const uint8_t *d, int n)
{
	uint8_t f[4 + 16 + 1], sum = 0;
	int i;

	if (n > 16) return;
	if (getenv("BATTLEPOD_INPUTLOG")) {	/* (each report to the pod, as sent) */
		printf("input:");
		for (i = 0; i < n; i++) printf(" %02X", d[i]);
		printf("%c", 10);
		fflush(stdout);
	}
	f[0] = 0x01; f[1] = 0x00; f[2] = (uint8_t)n; f[3] = (uint8_t)n;
	for (i = 0; i < n; i++) {
		f[4 + i] = d[i];
		sum += d[i];
	}
	f[4 + n] = sum;
	rx_append(f, (size_t)n + 5);
}

/* The pod is Red Planet's: the ROM's title selector counted a racer. */
static int live_rp(void)
{
	return m68k_read_memory_32(0x021B74B2u) != 0;
}

static void live_analog(uint8_t id, int v)
{
	uint8_t d[4] = { 0xC0, id, (uint8_t)(v >> 8), (uint8_t)v };
	/* A racer in its standard mode - the one a pilot sits down to - steers
	 * on the stick, A4, signed: LEFT is positive (measured: +0x80 swung a
	 * racer facing north toward the west). The keys and sticks
	 * were laid out for the Mech's two turn channels, left on A1 and right
	 * on A2 (0 to 0x80 each), so the two are made one. (A1 and A2 are the
	 * racer's veteran-mode pedals.) */
	if ((id == 0xA1 || id == 0xA2) && live_rp()) {
		static int left, right;
		int s;
		if (id == 0xA1) left = v; else right = v;
		s = left - right;
		d[1] = 0xA4;
		d[2] = (uint8_t)(s >> 8);
		d[3] = (uint8_t)s;
	}
	live_report(d, 4);
}

/* A racer reads its controls through a calibration of its own: the lowest and
 * highest it has seen of each axis (0x02154336, 0x0217CF68..74), as a pod's
 * pilot set it by moving the lever end to end. Done for them once each time a
 * racer becomes the viewer, and then the controls put back where they were. */
static void live_button(uint8_t id, int down);
static void live_rp_calibrate(void)
{
	static uint32_t viewer;
	static int stage;
	uint32_t v = m68k_read_memory_32(0x0218AEE4u);
	uint8_t d[4] = { 0xC0, 0, 0, 0 };
	int k, lo;

	if (!live_rp() || !v || m68k_read_memory_32(v + 2) != 12) return;
	if (v != viewer) { viewer = v; stage = 0; }
	/* A racer torn down and built again (out of the race, put back) starts
	 * its calibration over: the throttle's highest seen is back to -1000. */
	if (stage >= 5 && (int16_t)m68k_read_memory_16(0x0217CF6Au) == -1000) stage = 0;
	if (stage >= 5) return;
	stage++;
	if (stage == 5) {
		/* The racer starts in BASIC MODE (+0x89 bits 0 and 6, button 32):
		 * its pitch held level, the stick's fore and aft (A3) ignored.
		 * [game] mode picks the one a pilot sat down to - basic, standard
		 * (30: A3 pitches it), veteran (31: the pedals steer) or master
		 * (37) - pressed once each time the racer is built. */
		static const struct { const char *name; uint8_t id; } MODES[] = {
			{ "basic", 0x32 }, { "standard", 0x30 }, { "veteran", 0x31 }, { "master", 0x37 },
		};
		char m[32];
		size_t i;
		ini_str("game", "mode", "standard", m, sizeof m);
		for (i = 0; i < sizeof MODES / sizeof *MODES; i++)
			if (!strcmp(m, MODES[i].name)) { live_button(MODES[i].id, 1); live_button(MODES[i].id, 0); }
	}
	lo = stage % 2 == 1;
	for (k = 0; k < 5; k++) {
		int val = k == 0 ? (stage == 5 ? g_live_throttle : lo ? 0 : 0x340)
		        : k <= 2 ? (stage == 5 || lo ? 0 : 0x80)
		        : (stage == 5 ? 0 : lo ? -0x80 : 0x80);
		d[1] = (uint8_t)(0xA0 + k);
		d[2] = (uint8_t)(val >> 8);
		d[3] = (uint8_t)val;
		live_report(d, 4);
	}
}

static void live_button(uint8_t id, int down)
{
	uint8_t d[2] = { (uint8_t)(down ? 0xB1 : 0xB0), id };
	live_report(d, 2);
	if (down) radar_button(id);		/* 00 04 08: the secondary display's page */
}

/* A racer's fourth axis, A3: the stick pushed and pulled (+0x4E of its
 * input, 0x02154336), read in its Standard mode - the one a pilot sits down
 * to (+0x88 bit 7, set by button 30/33) - with a dead zone of 10 and its own
 * calibration, into its pitch (0x02155A48). Nothing sent it: the stick's
 * fore and aft did nothing. -0x80 to 0x80, forward positive; from the keys
 * (up and down arrows), a gamepad's right stick and [joy] stick_y, the
 * largest of them. [joy] stick_y_invert=1 turns it round. */
static int g_pitch_src[3];
static void live_pitch(int src, int v)
{
	static int sent = -9999;
	int i, best = 0;

	if (!live_rp()) return;
	g_pitch_src[src] = v;
	for (i = 0; i < 3; i++)
		if (abs(g_pitch_src[i]) > abs(best)) best = g_pitch_src[i];
	{
		static int inv = -1;
		if (inv < 0) inv = ini_int("joy", "stick_y_invert", 0) != 0;
		if (inv) best = -best;
	}
	if (best == sent) return;
	sent = best;
	{
		uint8_t d[4] = { 0xC0, 0xA3, (uint8_t)(best >> 8), (uint8_t)best };
		live_report(d, 4);
	}
}

/* The keypad on the coaming ([keypad] enabled=1 in the settings; off, the
 * number keys do nothing in 3.0). Its one job in a game: the override code.
 * With heat on (hub.py --heat), a Mech past 12 counts down to a shutdown and
 * shows a four-digit code on display 0x8F ("  CCCCss": the code, then the
 * seconds left); typed in order on the keypad before the count runs out, it
 * is SHUTDOWN AVOIDED. A key is a D0 report with the digit, 0 to 9 - the
 * handler at 0x021328C0 hands it to the checker at 0x0213561E, which takes
 * the digits from the first, as the Mech's +0xD0 holds them (the code in
 * its low 16 bits, which digit is next above). The top row and the number
 * pad both type. */

static void live_keypad(int digit)
{
	uint8_t d[2] = { 0xD0, (uint8_t)digit };
	live_report(d, 2);
}

static int live_rp(void);

static void live_key(SDL_Keycode k, int down, int repeat)
{
	if (g_keypad && down && !repeat && !live_rp()) {
		int digit = k >= SDLK_0 && k <= SDLK_9 ? (int)(k - SDLK_0)
			  : k >= SDLK_KP_1 && k <= SDLK_KP_9 ? (int)(k - SDLK_KP_1) + 1
			  : k == SDLK_KP_0 ? 0 : -1;
		if (digit >= 0) { live_keypad(digit); return; }
	}
	if (down && !repeat && !g_live_moded &&
	    (k == SDLK_a || k == SDLK_d)) {
		live_button(0x33, 1); live_button(0x33, 0);
		live_button(0x31, 1); live_button(0x31, 0);
		g_live_moded = 1;
	}
	switch (k) {
	case SDLK_w: case SDLK_s: case SDLK_x:
		if (!down) break;
		g_live_throttle = k == SDLK_x ? 0 : g_live_throttle + (k == SDLK_w ? 0x68 : -0x68);
		if (g_live_throttle < 0) g_live_throttle = 0;
		if (g_live_throttle > 0x340) g_live_throttle = 0x340;
		live_analog(0xA0, g_live_throttle);
		break;
	case SDLK_UP: case SDLK_DOWN:
		if (!repeat) live_pitch(0, down ? (k == SDLK_UP ? 0x80 : -0x80) : 0);
		break;
	case SDLK_b: if (!repeat) live_button(0xA8, down); break;	/* reverse: the racer's, and 3.0's Mech walks backward */
	case SDLK_F5: case SDLK_F6: case SDLK_F7: case SDLK_F8:	/* basic, standard, veteran, master */
		if (!repeat && live_rp())
			live_button(k == SDLK_F5 ? 0x32 : k == SDLK_F6 ? 0x30 : k == SDLK_F7 ? 0x31 : 0x37, down);
		break;
	case SDLK_1: case SDLK_2: case SDLK_3:
		if (!repeat && live_rp()) live_button(k == SDLK_1 ? 0x53 : k == SDLK_2 ? 0x3F : 0x3E, down);
		break;
	case SDLK_a: if (!repeat) live_analog(0xA1, down ? 0x80 : 0); break;
	case SDLK_d: if (!repeat) live_analog(0xA2, down ? 0x80 : 0); break;
	case SDLK_RETURN:
		if (!repeat) { live_button(0xA5, down); live_button(0xA6, down); live_button(0xA7, down); }
		break;
	default:
		if (!repeat) {
			static const struct { SDL_Keycode k; uint8_t id; } KEYS[] = {
				{ SDLK_SPACE, 0xA5 }, { SDLK_f, 0xA6 }, { SDLK_g, 0xA7 }, { SDLK_t, 0x40 },
				{ SDLK_l, 0x20 }, { SDLK_q, 0x51 }, { SDLK_e, 0x1C }, { SDLK_c, 0x28 },
				{ SDLK_r, 0x24 }, { SDLK_v, 0x2C }, { SDLK_z, 0x3D }, { SDLK_EQUALS, 0x3D },
				{ SDLK_KP_PLUS, 0x3D }, { SDLK_MINUS, 0x43 }, { SDLK_KP_MINUS, 0x43 },
				{ SDLK_F1, 0x00 }, { SDLK_F2, 0x04 }, { SDLK_F3, 0x08 },
			};
			size_t i;
			for (i = 0; i < sizeof KEYS / sizeof *KEYS; i++)
				if (KEYS[i].k == k) live_button(KEYS[i].id, down);
		}
		break;
	}
}

/* A gamepad, through SDL's controller mapping - an Xbox pad, or anything SDL
 * knows - laid out as the pod's own controls:
 *   left / right trigger   the pedals: turn left, right (A1, A2), as far as
 *                          each is pressed
 *   right stick            the stick: across twists the torso (A4), up and
 *                          down tips it (A3) - gently near the middle, for
 *                          aiming, quickly at the ends. In Red Planet across
 *                          steers (with the pedals) and up and down pitches,
 *                          as its stick does
 *   left stick up / down   the throttle lever: centred closed, pushed all the
 *                          way open; pulled back, open as far as it is pulled
 *                          with reverse held (A0, button A8 - 3.0's Mech walks
 *                          backward on it as the racer does)
 *   D-pad                  the stick's hat: twist left, right (51, 1C), look
 *                          up, down (24, 2C)
 *   X, A, B                fire groups 1, 2, 3 (A5, A6, A7)
 *   Y                      select a target (40)
 *   RB, LB                 zoom in, out (3D, 43)
 *   right stick click      centre the torso (28)
 *   left stick click       the searchlight (20)
 *   Back                   the next radar page: sector, map, damage,
 *                          contacts (Red Planet: the next camera, 53 3F 3E)
 *   Start                  the heat override code, typed while a shutdown
 *                          counts down (with heat on; the keypad's job)
 * The same reports the keyboard sends, sent when they change; the lever and
 * the stick only as they move, so the keys and a [joy] lever still work
 * beside them. [pad] stick_invert = 1 turns the right stick's up and down
 * round. */
static SDL_GameController *g_pad;

static void pad_button(int *held, int now, uint8_t id)
{
	if (now == *held) return;
	*held = now;
	live_button(id, now);
}

/* A stick's axis past its dead zone, squared - fine near the middle - to
 * +-top. */
static int pad_curve(int v, int top)
{
	float f = ((float)abs(v) - 7000.0f) / (32767.0f - 7000.0f);

	if (f <= 0.0f) return 0;
	if (f > 1.0f) f = 1.0f;
	return (v < 0 ? -1 : 1) * (int)(f * f * (float)top);
}

static void live_pad(void)
{
	static int sent_l = -1, sent_r = -1, sent_tw = 9999, sent_pt = 9999, lever = -99999, rev;
	static int held[12], back, start, view, inv = -1;
	int rp, lt, rt, rx, ry, ly, l, r;

	if (!g_pad) {
		int i;
		for (i = 0; i < SDL_NumJoysticks() && !g_pad; i++)
			if (SDL_IsGameController(i) && (g_pad = SDL_GameControllerOpen(i)))
				printf("gamepad: %s\n", SDL_GameControllerName(g_pad));
		if (!g_pad) return;
	}
	if (!SDL_GameControllerGetAttached(g_pad)) {
		SDL_GameControllerClose(g_pad);
		g_pad = NULL;
		return;
	}
#define PAD_AXIS(a) SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_##a)
#define PAD_BTN(b) SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_##b)
	rp = live_rp();
	if (inv < 0) inv = ini_int("pad", "stick_invert", 0) != 0;

	/* The pedals: the triggers, 0 to 32767, a little slack at the top of
	 * their travel ignored. */
	lt = PAD_AXIS(TRIGGERLEFT);
	rt = PAD_AXIS(TRIGGERRIGHT);
	l = lt > 2000 ? (lt - 2000) * 0x80 / (32767 - 2000) : 0;
	r = rt > 2000 ? (rt - 2000) * 0x80 / (32767 - 2000) : 0;

	/* The stick: the right one, up positive. */
	rx = PAD_AXIS(RIGHTX);
	ry = -PAD_AXIS(RIGHTY);
	if (inv) ry = -ry;
	if (rp) {
		/* The racer steers on its stick, which live_analog makes of the
		 * two turn channels: the stick and the pedals, the larger. */
		int sx = pad_curve(rx, 0x80);
		if (-sx > l) l = -sx;
		if (sx > r) r = sx;
		live_pitch(1, pad_curve(ry, 0x80));
	} else {
		/* The torso, as the CPU pilots turn it: A4 > 0 twists it left
		 * (0x40 some 22 degrees a second), A3 > 0 tips it down. */
		int tw = -pad_curve(rx, 0xC0), pt = -pad_curve(ry, 0x60);
		if (tw != sent_tw) { sent_tw = tw; live_analog(0xA4, tw); }
		if (pt != sent_pt) { sent_pt = pt; live_analog(0xA3, pt); }
	}
	if ((l || r) && !g_live_moded) {		/* as the keyboard's first turn */
		live_button(0x33, 1); live_button(0x33, 0);
		live_button(0x31, 1); live_button(0x31, 0);
		g_live_moded = 1;
	}
	if (l != sent_l) { sent_l = l; live_analog(0xA1, l); }
	if (r != sent_r) { sent_r = r; live_analog(0xA2, r); }

	/* The lever: the left stick's up and down, taken when it moves. */
	ly = -PAD_AXIS(LEFTY);
	if (lever == -99999 || abs(ly - lever) > 600) {
		int mag = abs(ly) > 7000 ? (abs(ly) - 7000) * 0x340 / (32767 - 7000) : 0, b = ly < -7000;
		lever = ly;
		if (mag > 0x340) mag = 0x340;
		if (b != rev) { rev = b; live_button(0xA8, b); }
		if (mag != g_live_throttle) { g_live_throttle = mag; live_analog(0xA0, mag); }
	}

	pad_button(&held[0], PAD_BTN(DPAD_UP), 0x24);
	pad_button(&held[1], PAD_BTN(DPAD_DOWN), 0x2C);
	pad_button(&held[2], PAD_BTN(DPAD_LEFT), 0x51);
	pad_button(&held[3], PAD_BTN(DPAD_RIGHT), 0x1C);
	pad_button(&held[4], PAD_BTN(X), 0xA5);
	pad_button(&held[5], PAD_BTN(A), 0xA6);
	pad_button(&held[6], PAD_BTN(B), 0xA7);
	pad_button(&held[7], PAD_BTN(Y), 0x40);
	pad_button(&held[8], PAD_BTN(RIGHTSHOULDER), 0x3D);
	pad_button(&held[9], PAD_BTN(LEFTSHOULDER), 0x43);
	pad_button(&held[10], PAD_BTN(RIGHTSTICK), 0x28);
	pad_button(&held[11], PAD_BTN(LEFTSTICK), 0x20);

	if (PAD_BTN(BACK) && !back) {
		if (rp) {
			static const uint8_t CAM[3] = { 0x53, 0x3F, 0x3E };
			view = (view + 1) % 3;
			live_button(CAM[view], 1);
			live_button(CAM[view], 0);
		} else if ((g_rpage + 1) % 4 < 3) {
			int id = ((g_rpage + 1) % 4) * 4;	/* 00 04 08: the pod's own page buttons */
			live_button((uint8_t)id, 1);
			live_button((uint8_t)id, 0);
		} else {
			g_rpage = 3;			/* contacts: the radar window's own */
		}
	}
	back = PAD_BTN(BACK);

	if (PAD_BTN(START) && !start && !rp) {
		/* The override code, as the Mech's +0xD0 holds it while a
		 * shutdown counts down (live_keypad) */
		uint32_t mech = m68k_read_memory_32(0x0218AEE4u), v = 0;
		if (mech >= 0x02000000u && mech < 0x02400000u) v = m68k_read_memory_32(mech + 0xD0);
		if ((v & 0x40000000u) && ((v >> 26) & 0xFF) == 16) {
			int sh;
			for (sh = 12; sh >= 0; sh -= 4) live_keypad((int)((v >> sh) & 0xF));
		}
	}
	start = PAD_BTN(START);
#undef PAD_AXIS
#undef PAD_BTN
}

/* The USB controllers of [joy], read each pump (Windows). The lever takes
 * the throttle whenever it moves, so the keys still work beside it. */
static void live_joy(void)
{
#ifdef _WIN32
	static DWORD scanned;
	static int last_lever = -1, sent_l = -1, sent_r = -1;
	char buf[96];
	int a, i, x;

	if (g_joy_on < 0) {
		g_joy_on = ini_int("joy", "enabled", 1);
		g_joy_dead = ini_int("joy", "deadzone", 4) * 10;
		for (a = 0; a < J_AXES; a++) {
			ini_str("joy", J_AXIS_KEY[a][0], J_AXIS_KEY[a][1], buf, sizeof buf);
			jref_parse(&g_jaxis[a], buf);
		}
		for (a = 0; a < J_NBTN; a++) {
			ini_str("joy", J_BTN[a].key, J_BTN[a].def, buf, sizeof buf);
			jref_parse(&g_jbtn[a], buf);
		}
	}
	if (!g_joy_on) return;
	if (!scanned || GetTickCount() - scanned > 2000) { joy_scan(); scanned = GetTickCount(); }
	for (i = 0; i < JMAX; i++) {
		if (!g_jd[i].ok) continue;
		g_jd[i].st.dwSize = sizeof g_jd[i].st;
		g_jd[i].st.dwFlags = JOY_RETURNALL;
		if (joyGetPosEx((UINT)i, &g_jd[i].st) != JOYERR_NOERROR) g_jd[i].ok = 0;
	}

	x = joy_axis(&g_jaxis[J_THROTTLE]);
	if (x >= 0) {
		int v = x <= g_joy_dead ? 0 : (x - g_joy_dead) * 0x340 / (1000 - g_joy_dead);
		if (last_lever < 0 || abs(x - last_lever) > 4) {
			last_lever = x;
			if (v != g_live_throttle) { g_live_throttle = v; live_analog(0xA0, v); }
		}
	}
	x = joy_axis(&g_jaxis[J_STICK_X]);
	if (x >= 0) {
		int c = x * 2 - 1000, l, r;
		c = c > g_joy_dead ? (c - g_joy_dead) * 1000 / (1000 - g_joy_dead)
		  : c < -g_joy_dead ? (c + g_joy_dead) * 1000 / (1000 - g_joy_dead) : 0;
		if (c && !g_live_moded) {
			live_button(0x33, 1); live_button(0x33, 0);
			live_button(0x31, 1); live_button(0x31, 0);
			g_live_moded = 1;
		}
		l = c < 0 ? -c * 0x80 / 1000 : 0;
		r = c > 0 ? c * 0x80 / 1000 : 0;
		if (l != sent_l) { sent_l = l; live_analog(0xA1, l); }
		if (r != sent_r) { sent_r = r; live_analog(0xA2, r); }
	}
	x = joy_axis(&g_jaxis[J_STICK_Y]);
	if (x >= 0) {
		int c = 1000 - x * 2;		/* forward (low) positive */
		c = c > g_joy_dead ? (c - g_joy_dead) * 1000 / (1000 - g_joy_dead)
		  : c < -g_joy_dead ? (c + g_joy_dead) * 1000 / (1000 - g_joy_dead) : 0;
		live_pitch(2, c * 0x80 / 1000);
	}
	for (a = 0; a < J_NBTN; a++) {
		int h = joy_held(&g_jbtn[a]);
		if (h == g_jheld[a]) continue;
		g_jheld[a] = h;
		live_button(J_BTN[a].id1, h);
		if (J_BTN[a].id2) live_button(J_BTN[a].id2, h);
		if (J_BTN[a].id3) live_button(J_BTN[a].id3, h);
	}
#endif
}

/* Called from the run loop. Walks whatever new Remote I/O bytes the firmware
 * has put on the wire since last time, redraws, and pumps events. */
static void live_pump(uint64_t step)
{
	static struct rio_reader rd;
	SDL_Event e;
	int i;

	rio_feed(&rd, &g_panel);
	snd_pump();
	/* Red Planet has no advanced mode to switch on (buttons 33 and 31 are
	 * the Mech's), and its controls want calibrating. */
	if (live_rp()) {
		static Uint32 lever_at;
		Uint32 now = SDL_GetTicks();
		g_live_moded = 1;
		live_rp_calibrate();
		/* The throttle's position, again twice a second: a racer built
		 * anew (out of the race and put back) starts with it shut, and
		 * the keys only report a change. */
		if (now - lever_at > 500) {
			lever_at = now;
			live_analog(0xA0, g_live_throttle);
		}
	}

	while (SDL_PollEvent(&e)) {
		if (e.type == SDL_QUIT) g_quit = 1;
		if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_ESCAPE) g_quit = 1;
		if (g_capture && (e.type == SDL_KEYDOWN || e.type == SDL_KEYUP))
			live_key(e.key.keysym.sym, e.type == SDL_KEYDOWN, e.key.repeat);
		if (e.type == SDL_KEYDOWN && !e.key.repeat) radar_key(e.key.keysym.sym, 1);
		/* Closing the radar closes the radar; closing the view, the cockpit. */
		if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_CLOSE) {
			if (g_rw && e.window.windowID == SDL_GetWindowID(g_rw))
				radar_close();
			else	/* (SDL_QUIT comes only with the last window: with the
				 * radar open, the view's X did nothing) */
				g_quit = 1;
		}
	}
	radar_draw();
	if (g_capture) { live_pad(); live_joy(); }
	if (g_capture && g_keypad && getenv("BATTLEPOD_AUTOCODE") && !live_rp()) {
		/* (BATTLEPOD_AUTOCODE: the cockpit types the override code itself
		 * as each shutdown starts - for testing the keypad without a pilot) */
		static uint32_t typed;
		uint32_t mech = m68k_read_memory_32(0x0218AEE4u), v = 0;
		if (mech >= 0x02000000u && mech < 0x02400000u) v = m68k_read_memory_32(mech + 0xD0);
		static uint32_t seen;
		if (v != seen) {
			seen = v;
			printf("autocode: +0xD0 = %08X\n", (unsigned)v);
		}
		if ((v & 0x40000000u) && ((v >> 26) & 0xFF) == 16 && v != typed) {
			int sh;
			typed = v;
			printf("autocode: typing %04X\n", (unsigned)(v & 0xFFFF));
			fflush(stdout);
			for (sh = 12; sh >= 0; sh -= 4) live_keypad((int)((v >> sh) & 0xF));
		}
	}
	if (g_capture) {
		/* A weapon's recycle bar falling from ready is that weapon fired:
		 * the shot effects take this cockpit's own shots from here. */
		static int prev[6];
		int k;
		g_fx_panel = 1;
		for (k = 0; k < 6; k++) {
			int b = g_panel.bar_set[0x80 + k] ? g_panel.bar[0x80 + k] : 0;
			if (prev[k] >= 6 && b <= 3 && g_panel.text_set[0x80 + k])
				fx_own_fire(k, g_panel.text[0x80 + k], g_clock_val);
			prev[k] = b;
		}
	}
	if (g_vt && g_capture) {
		/* The pod's own latest frame, drawn from its own camera. */
		static struct raster f;
		static int drawn_seq = -1;
		int models;
		static Uint32 strip_at;
		int fresh = g_frame_latest.have_cam && g_frame_latest.seq != drawn_seq;
		if (g_interp) {
			/* The pod makes about twenty frames a second. Between two
			 * of them the view is drawn at the display's pace, the eye
			 * and everything that moved part of the way from the one to
			 * the other - a frame behind, and smooth. */
			static struct pod_frame a, b, mix;
			static Uint32 ta, tb, drawn_at;
			static int have_a;
			Uint32 now = SDL_GetTicks();
			if (fresh) {
				if (b.have_cam) { a = b; ta = tb; have_a = 1; }
				b = g_frame_latest;
				tb = now;
				drawn_seq = g_frame_latest.seq;
			}
			if (b.have_cam && (fresh || now - drawn_at >= 14)) {
				float t = 1.0f;
				if (have_a && tb > ta) {
					t = (float)(now - tb) / (float)(tb - ta);
					if (t > 1.0f) t = 1.0f;
				}
				if (have_a && t < 1.0f && frame_blend(&mix, &a, &b, t))
					frame_draw(&f, &mix, &models, 0);
				else
					frame_draw(&f, &b, &models, 0);
				SDL_UpdateTexture(g_vt, NULL, f.px, RAS_W * 3);
				view_share(f.px);
				drawn_at = now;
				fresh = 1;
				if (getenv("BATTLEPOD_FPS")) {
					/* (BATTLEPOD_FPS: draws a second, and the pod's frames) */
					static Uint32 since, prev_draw, worst, pod_at, pod_worst; static int draws, pods; static int last_seq;
					if (prev_draw && now - prev_draw > worst) worst = now - prev_draw;
					prev_draw = now;
					draws++;
					if (b.seq != last_seq) {
						if (pod_at && now - pod_at > pod_worst) pod_worst = now - pod_at;
						pod_at = now;
						pods++; last_seq = b.seq;
					}
					if (now - since >= 5000) {
						if (since) printf("view: %.1f draws a second (longest gap %u ms) from %.1f pod frames (longest %u ms)\n",
								  draws * 1000.0 / (now - since), (unsigned)worst,
								  pods * 1000.0 / (now - since), (unsigned)pod_worst);
						fflush(stdout);
						since = now; draws = pods = 0; worst = pod_worst = 0;
					}
				}
			}
		}
		else if (fresh) {
			frame_draw(&f, &g_frame_latest, &models, 0);
			drawn_seq = g_frame_latest.seq;
			SDL_UpdateTexture(g_vt, NULL, f.px, RAS_W * 3);
			view_share(f.px);
		}
		/* With the strip, at least ten times a second: the panel changes
		 * between frames too. */
		if (fresh || (g_strip && SDL_GetTicks() - strip_at > 100)) {
			SDL_Rect pic = { 0, 0, g_view_w, g_view_h };
			SDL_SetRenderDrawColor(g_vr, 0, 0, 0, 255);
			SDL_RenderClear(g_vr);
			SDL_RenderCopy(g_vr, g_vt, NULL, &pic);
			if (g_strip) {
				draw_strip(g_vr, &g_panel, g_view_h, g_view_w);
				strip_at = SDL_GetTicks();
			}
			if (g_banner[0]) {
				/* The result, centred on the view, a line a row. */
				const char *l = g_banner;
				int rows = 1, wide = 0, cur = 0, px, y, k;
				for (k = 0; g_banner[k]; k++) {
					if (g_banner[k] == '\n') { rows++; cur = 0; }
					else if (++cur > wide) wide = cur;
				}
				px = g_view_w / (wide * 6 + 8);
				if (px > 5) px = 5;
				if (px < 1) px = 1;
				{
					SDL_Rect box = { (g_view_w - (wide * 6 + 8) * px) / 2, (g_view_h - (rows * 10 + 4) * px) / 2,
							 (wide * 6 + 8) * px, (rows * 10 + 4) * px };
					SDL_SetRenderDrawBlendMode(g_vr, SDL_BLENDMODE_BLEND);
					SDL_SetRenderDrawColor(g_vr, 0, 0, 0, 200);
					SDL_RenderFillRect(g_vr, &box);
					y = box.y + 3 * px;
					for (k = 0; k < rows; k++) {
						const char *e = strchr(l, '\n');
						int len = e ? (int)(e - l) : (int)strlen(l);
						if (k == 0) SDL_SetRenderDrawColor(g_vr, 255, 170, 40, 255);
						else SDL_SetRenderDrawColor(g_vr, 230, 230, 230, 255);
						text(g_vr, box.x + 4 * px, y, px, l, len);
						y += 10 * px;
						l = e ? e + 1 : l + len;
					}
				}
			}
			if (g_caption[0] && !g_banner[0]) {
				/* The caption: small, over the top of the view. */
				int len = (int)strlen(g_caption), px = g_view_w / (len * 6 + 8);
				if (px > 3) px = 3;
				if (px < 1) px = 1;
				{
					SDL_Rect box = { (g_view_w - (len * 6 + 8) * px) / 2, 4 * px, (len * 6 + 8) * px, 14 * px };
					SDL_SetRenderDrawBlendMode(g_vr, SDL_BLENDMODE_BLEND);
					SDL_SetRenderDrawColor(g_vr, 0, 0, 0, 170);
					SDL_RenderFillRect(g_vr, &box);
					SDL_SetRenderDrawColor(g_vr, 255, 170, 40, 255);
					text(g_vr, box.x + 4 * px, box.y + 3 * px, px, g_caption, len);
				}
			}
			SDL_RenderPresent(g_vr);
		}
	}

	for (i = 0; i < NPANELS; i++) {
		if (!g_lr[i]) continue;
		PANELS[i].draw(g_lr[i], &g_panel);
		SDL_RenderPresent(g_lr[i]);
	}
	if (g_vt && g_mesh_ready) {
		/* Drawn here and now, by src/raster.h, from geometry src/mesh.h took
		 * out of the archive sitting in the emulator's own memory. Nothing
		 * on disk, nothing from Python. */
		static struct raster f;
		struct ras_cam cam;
		float floor;

		ras_frame_on(g_draw, &cam, 3.4f, &floor);
		cam.turn = (float)((step / (double)LIVE_EVERY) * 0.04);
		cam.pitch = 0.10f;
		ras_draw(&f, g_draw, &cam, floor, 1);
		SDL_UpdateTexture(g_vt, NULL, f.px, RAS_W * 3);
		SDL_RenderClear(g_vr);
		SDL_RenderCopy(g_vr, g_vt, NULL, NULL);
		SDL_RenderPresent(g_vr);
	} else if (g_vt && g_frames_n > 0) {
		long at = (long)((step / LIVE_EVERY) % (uint64_t)g_frames_n);
		SDL_UpdateTexture(g_vt, NULL,
				  g_frames_buf + at * (long)g_view_w * g_view_h * 3,
				  g_view_w * 3);
		SDL_RenderClear(g_vr);
		SDL_RenderCopy(g_vr, g_vt, NULL, NULL);
		SDL_RenderPresent(g_vr);
	}
	{
		char t[96];
		snprintf(t, sizeof t, "%s  -  %u frames, %llu instructions",
			 PANELS[0].title, g_panel.frames, (unsigned long long)step);
		if (g_lw[0]) SDL_SetWindowTitle(g_lw[0], t);
	}
}

/* The emulator outruns the cockpit by a wide margin - a budget that would be
 * minutes of pod time goes by in seconds - so when the run ends the windows
 * stay up with the panel in its final state until they are closed. */
static void live_hold(uint64_t step)
{
	uint64_t spin = step;

	if (g_clock_rt)
		printf("\nlive clock: timebase %u, wall %u (hundredths)\n",
		       g_clock_val, g_clock_wall);
	if (getenv("BATTLEPOD_NO_HOLD")) return;	/* headless: nobody to close it */
	while (!g_quit) {
		live_pump(spin);
		spin += LIVE_EVERY;
		SDL_Delay(33);
	}
}

static void live_close(void)
{
	int i;

	radar_close();
	snd_close();
	for (i = 0; i < NPANELS; i++) {
		if (g_lr[i]) SDL_DestroyRenderer(g_lr[i]);
		if (g_lw[i]) SDL_DestroyWindow(g_lw[i]);
	}
	if (g_vt) SDL_DestroyTexture(g_vt);
	if (g_vr) SDL_DestroyRenderer(g_vr);
	if (g_vw) SDL_DestroyWindow(g_vw);
	free(g_frames_buf);
	SDL_Quit();
}

#endif /* BATTLEPOD_SDL */

/* ---------------------------------------------------- boot monitor stub */

/* The pod's boot ROM is not in the release, but the firmware calls it. Six
 * thunks at 0x0212C72C dispatch through [[0x0216FADE] + n], and that pointer
 * is statically 0x02000400 - immediately after the vector table at VBR, with
 * a globals block at 0x02000800 passed in A6. So the monitor exports a service
 * table right above its vectors.
 *
 * This installs a table of stubs that return "nothing, no error", which is a
 * safe answer for a poll, and counts which slots the firmware actually calls -
 * that enumeration is the monitor's API surface. */

#define MON_SLOTS    32
#define MON_STUB_OFF  0x200
#define MON_STUB_SZ   16
/* The received-packet buffer sits past the stubs. It used to be at +0x400,
 * which put the packet body at 0x02000804 with the default monitor base - and
 * the firmware's timebase is at 0x02000808, four bytes into it. So
 * `--clock` overwrote bytes 4 through 7 of every injected packet with a
 * counter, and any handler reading a field there saw the clock. `0xF8`'s
 * create selector is at +0x02 and spans into that hole, which is why it could
 * never be set from the wire. Moved clear; `mon_install` now refuses to let
 * the two overlap silently. */
#define MON_PKT_OFF   0x600		/* received-packet buffer, past the stubs */
#define MON_SLOT_RECV 6			/* +0x18: poll for a received packet */
#define MON_SLOT_SEND 9			/* +0x24: transmit, D0 node, D1 length, A0 buffer */

/* --send-log: every packet the pod transmits, one per line - the timebase,
 * the node it went to, then the bytes from the opcode on - in the form
 * --packet-file reads, so one pod's traffic can be fed to another. The
 * sender at 0x021468A4 reaches the monitor's +0x24 through 0x0212C78E; a
 * zero back is success, which the stub already returns. */
static FILE *g_sendlog;
static uint32_t g_sent;

static void mon_send_called(void)
{
	uint32_t node = m68k_get_reg(NULL, M68K_REG_D0) & 0xFFFF;
	uint32_t len = m68k_get_reg(NULL, M68K_REG_D1) & 0xFFFF;
	uint32_t buf = m68k_get_reg(NULL, M68K_REG_A0), i;
	uint32_t now = m68k_read_memory_32(0x02000808);

	g_sent++;
	if (len > 512) len = 512;
	if (g_net) {
		uint8_t pkt[512];
		for (i = 0; i < len; i++) pkt[i] = (uint8_t)m68k_read_memory_8(buf + i);
		net_send_packet(node, pkt, len);
	}
	if (!g_sendlog) return;
	fprintf(g_sendlog, "# t %u node %u\n", now, node);
	for (i = 0; i < len; i++)
		fprintf(g_sendlog, "%02X%s", m68k_read_memory_8(buf + i), i + 1 < len ? " " : "\n");
}

static uint32_t g_mon, g_monstub;
static uint32_t g_clock_addr;	/* defined with --clock below; checked here */
static uint32_t g_moncall[MON_SLOTS];
/* The mission interpreter's fetch-decode loop dispatches on D0. Logging that
 * register at one address gives the exact opcode stream a mission executes,
 * which is the only ground truth there is for a bytecode disassembler working
 * from operand lengths it inferred. */
#define VMTRACE_PC  0x021198A6u
#define VMTRACE_MAX 8192
static uint32_t g_vmtrace;
static unsigned g_vmtrace_n;
static uint8_t  g_vmops[VMTRACE_MAX];
/* The interpreter's bytecode program counter is a pointer in its own frame at
 * `(-$10e,A6)` - that is the cell every operand-taking arm steps with
 * `addq.l #1`. Logging it alongside the opcode turns the opcode stream into
 * something a disassembly can be lined up against, which is what it takes to
 * find the loop in a trace of eight thousand instructions. */
#define VMTRACE_FRAME_PC (-0x10e)
static uint32_t g_vmpcs[VMTRACE_MAX];

#define MAX_PKTS 8192			/* a whole map, or a recorded pod's traffic */
static uint8_t  g_pkt[MAX_PKTS][512];
static uint32_t g_pktlen[MAX_PKTS];

/* Queue one packet written as hex bytes. */
static int pkt_add(const char *h)
{
	if (g_npkts >= MAX_PKTS) {
		fprintf(stderr, "too many packets: %d is the limit\n", MAX_PKTS);
		return 0;
	}
	g_pktlen[g_npkts] = 0;
	while (*h && g_pktlen[g_npkts] < sizeof g_pkt[0]) {
		char *e;
		long b;
		while (*h == ' ' || *h == ',' || *h == '\t' || *h == '\r' || *h == '\n') h++;
		if (!*h) break;
		b = strtol(h, &e, 16);
		if (e == h) { fprintf(stderr, "a packet wants hex bytes\n"); return 0; }
		g_pkt[g_npkts][g_pktlen[g_npkts]++] = (uint8_t)b;
		h = e;
	}
	g_npkts++;
	g_pkt_queued++;
	return 1;
}

/* Queue one packet as bytes. Used for what arrives from a hub. */
static int pkt_add_raw(const uint8_t *d, uint32_t n)
{
	if (g_npkts >= MAX_PKTS) return 0;
	if (n > sizeof g_pkt[0]) n = sizeof g_pkt[0];
	memcpy(g_pkt[g_npkts], d, n);
	g_pktlen[g_npkts] = n;
	g_npkts++;
	g_pkt_queued++;
	return 1;
}

/* DUART channel A's receive data, grown at run time: what --rio-in gave,
 * then whatever a keyboard or a hub adds. Bytes already delivered are
 * compacted away so a long session does not run out of room. */
static char g_rxbuf[1 << 20];

static void rx_append(const uint8_t *d, size_t n)
{
	if (g_in[0] != g_rxbuf) {
		size_t left = g_inlen[0] - g_inpos[0];
		if (left > sizeof g_rxbuf) left = sizeof g_rxbuf;
		if (left) memcpy(g_rxbuf, g_in[0] + g_inpos[0], left);
		g_in[0] = g_rxbuf;
		g_inpos[0] = 0;
		g_inlen[0] = left;
	}
	if (g_inpos[0] > sizeof g_rxbuf / 2) {
		memmove(g_rxbuf, g_rxbuf + g_inpos[0], g_inlen[0] - g_inpos[0]);
		g_inlen[0] -= g_inpos[0];
		g_inpos[0] = 0;
	}
	if (g_inlen[0] + n > sizeof g_rxbuf) return;
	memcpy(g_rxbuf + g_inlen[0], d, n);
	g_inlen[0] += n;
}

/* --net HOST:PORT: the pod on a network of pods, through a hub.
 *
 * One UDP datagram per message, first byte its kind:
 *   pod -> hub  'H' node          hello, sent until the hub answers
 *               'P' node bytes    a packet the pod transmitted, and to where
 *   hub -> pod  'P' bytes         a packet for the pod to receive
 *               'R' bytes         Remote I/O input: the panel, from afar
 * The hub is the segment: it relays what each pod sends to the others, and it
 * is where the console's messages come from. */
#ifdef _WIN32
#include <winsock2.h>
typedef SOCKET net_sock;
#define NET_BAD INVALID_SOCKET
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <unistd.h>
typedef int net_sock;
#define NET_BAD (-1)
#endif

static net_sock g_netsock = NET_BAD;
static struct sockaddr_in g_hub;
static int g_netnode = 1, g_net_heard, g_net_quit;
static uint32_t g_net_hello_at, g_net_in, g_net_out;

static void net_send(const uint8_t *d, int n)
{
	if (g_netsock == NET_BAD) return;
	sendto(g_netsock, (const char *)d, n, 0, (struct sockaddr *)&g_hub, sizeof g_hub);
}

static int net_open(const char *spec)
{
	char host[256];
	const char *colon = strrchr(spec, ':');
	size_t hl;

	if (!colon || (hl = (size_t)(colon - spec)) >= sizeof host) return 0;
	memcpy(host, spec, hl);
	host[hl] = 0;
#ifdef _WIN32
	{
		WSADATA w;
		u_long on = 1;
		if (WSAStartup(MAKEWORD(2, 2), &w)) return 0;
		g_netsock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
		if (g_netsock == NET_BAD) return 0;
		ioctlsocket(g_netsock, FIONBIO, &on);
	}
#else
	g_netsock = socket(AF_INET, SOCK_DGRAM, 0);
	if (g_netsock == NET_BAD) return 0;
	fcntl(g_netsock, F_SETFL, fcntl(g_netsock, F_GETFL) | O_NONBLOCK);
#endif
	memset(&g_hub, 0, sizeof g_hub);
	g_hub.sin_family = AF_INET;
	g_hub.sin_port = htons((unsigned short)atoi(colon + 1));
	g_hub.sin_addr.s_addr = inet_addr(host);
	return 1;
}

/* Called every few thousand instructions: say hello until the hub answers,
 * and take whatever it has sent. The datagrams are docs/api.md. */
/* SecCom: the 68020's messages to the secondary display's Amiga - a ring of
 * 32 slots of 42 bytes at +0x132 of the block whose address is kept at
 * 0x02194452. 0x0212C1EC takes the slot after the write index (+0x12A),
 * none if that is the read index (+0x12E): full; 0x0212C256 moves the write
 * index on. The Amiga moved the read index; nothing did here, so after 32
 * messages every one after was dropped. We are the Amiga now: each message
 * is taken (BATTLEPOD_SECLOG=FILE logs them, %d the node) and the ring is
 * kept empty. */
#define SEC_CODES 64
static struct { uint32_t code; uint8_t b[42]; uint32_t at; int n; } g_sec[SEC_CODES];	/* the last of each code */
static int g_nsec;

/* --auto-override: a CPU pilot's pod types its own overheat override code
 * (the keypad's D0 digit reports, fed to channel A's receiver as the hub's
 * 'R' are) as each shutdown starts. And every pod with --net tells the hub
 * its Mech's heat once a second - 'T' node heat(2) pending - so the CPU
 * pilots can hold their fire while it cools. (3.0 only, as below.) */
static int g_auto_override;

static void heat_tick(void)
{
	static uint32_t typed, told;
	uint32_t mech = mem32(0x0218AEE4u), v, heat;

	if (mech < 0x02000000u || mech >= 0x02400000u) return;
	v = mem32(mech + 0xD0);
	heat = (uint32_t)(uint16_t)m68k_read_memory_16(mech + 0x98);
	if (g_auto_override && (v & 0x40000000u) && ((v >> 26) & 0xFF) == 16 && v != typed) {
		int sh;
		typed = v;
		for (sh = 12; sh >= 0; sh -= 4) {
			uint8_t f[7] = { 0x01, 0x00, 2, 2, 0xD0, (uint8_t)((v >> sh) & 0xF), 0 };
			f[6] = (uint8_t)(f[4] + f[5]);
			rx_append(f, sizeof f);
		}
		printf("auto-override: typed %04X\n", (unsigned)(v & 0xFFFF));
	}
	if (g_clock_val - told >= 20) {			/* (five times a second) */
		/* (and the torso's tip, degrees x 10 - +0x100, which analog A3
		 * moves: the CPU pilots aim up and down by it) */
		uint32_t pf = m68k_read_memory_32(mech + 0x100);
		float pitch;
		int16_t p10;
		memcpy(&pitch, &pf, 4);
		p10 = (int16_t)(pitch > 3000.0f ? 30000 : pitch < -3000.0f ? -30000 : (int)(pitch * 10.0f));
		/* (and its twist, +0xFC, which analog A4 moves: degrees x 10) */
		uint32_t tf = m68k_read_memory_32(mech + 0xFC);
		float twist;
		int16_t t10;
		memcpy(&twist, &tf, 4);
		t10 = (int16_t)(twist > 3000.0f ? 30000 : twist < -3000.0f ? -30000 : (int)(twist * 10.0f));
		/* (and what is under its crosshair: the target record's entity,
		 * +0x67C - pick_answer's work - 0 for nothing) */
		uint32_t xe = m68k_read_memory_32(mech + 0x67C);
		uint8_t t[11] = { 'T', (uint8_t)g_netnode, (uint8_t)(heat >> 8), (uint8_t)heat, (uint8_t)(v != 0),
				  (uint8_t)((uint16_t)p10 >> 8), (uint8_t)p10, (uint8_t)((uint16_t)t10 >> 8), (uint8_t)t10,
				  (uint8_t)(xe > 0xFFFF ? 0 : xe >> 8), (uint8_t)(xe > 0xFFFF ? 0 : xe) };
		told = g_clock_val;
		net_send(t, sizeof t);
	}
}

static void seccom_drain(void)
{
	static FILE *log;
	static int tried;
	uint32_t base = mem32(0x02194452u), w, r, k, guard = 0;

	if (mem32(0x021B74B2u)) {	/* (3.0 only: Red Planet, the ROM's other game, keeps other things there) */
		/* Red Planet: the same 'T' report, only what is under the racer's
		 * crosshair (its target record, racer +0x3B8) filled in - the CPU
		 * racers let a drill go on it */
		static uint32_t rtold;
		uint32_t racer = mem32(0x0218AEE4u);
		if (racer >= 0x02000000u && racer < 0x02400000u && g_clock_val - rtold >= 20) {
			uint32_t xe = mem32(racer + 0x3B8);
			uint8_t t[11] = { 'T', (uint8_t)g_netnode, 0, 0, 0, 0, 0, 0, 0,
					  (uint8_t)(xe > 0xFFFF ? 0 : xe >> 8), (uint8_t)(xe > 0xFFFF ? 0 : xe) };
			rtold = g_clock_val;
			net_send(t, sizeof t);
		}
		return;
	}
	heat_tick();
	if (base < 0x40000000u || base > 0x4008FFFFu) return;
	w = mem32(base + 0x12A) & 31;
	r = mem32(base + 0x12E) & 31;
	if (!tried) {
		const char *path = getenv("BATTLEPOD_SECLOG");
		tried = 1;
		if (path) {
			char p[512];
			snprintf(p, sizeof p, path, g_netnode);
			log = fopen(p, "w");
		}
	}
	while (r != w && guard++ < 32) {
		uint32_t slot = base + 0x132 + r * 42, code = mem32(slot);
		uint8_t b[42];
		int i;
		for (k = 0; k < 42; k++) b[k] = (uint8_t)m68k_read_memory_8(slot + k);
		for (i = 0; i < g_nsec && g_sec[i].code != code; i++) ;
		if (i == g_nsec && g_nsec < SEC_CODES) g_nsec++;
		if (i < SEC_CODES) {
			g_sec[i].code = code;
			memcpy(g_sec[i].b, b, 42);
			g_sec[i].at = g_clock_val;
			g_sec[i].n++;
		}
		if (log) {
			fprintf(log, "%u", g_clock_val);
			for (k = 0; k < 42; k++) fprintf(log, k % 4 == 0 ? " %02X" : "%02X", b[k]);
			fputc('\n', log);
		}
		r = (r + 1) & 31;
	}
	if (log) {
		/* (and the block below the ring, once a second when it moved:
		 * what the Amiga read for itself) */
		static uint8_t last[0x12A];
		static uint32_t when;
		uint8_t cur[0x12A];
		for (k = 0; k < 0x12A; k++) cur[k] = (uint8_t)m68k_read_memory_8(base + k);
		if (g_clock_val - when >= 100 && memcmp(cur, last, sizeof cur)) {
			when = g_clock_val;
			memcpy(last, cur, sizeof cur);
			fprintf(log, "H %u", g_clock_val);
			for (k = 0; k < 0x12A; k++) fprintf(log, k % 4 == 0 ? " %02X" : "%02X", cur[k]);
			fputc('\n', log);
		}
		{
			/* (and this pod's own Mech, the arena slot its node names:
			 * "M time bytes", once a second) */
			static uint32_t mwhen;
			uint32_t ent = mem32(0x02189F10u + 4u * (uint32_t)g_netnode);
			if (g_clock_val - mwhen >= 100 && ent >= 0x02000000u && ent < 0x02400000u) {
				mwhen = g_clock_val;
				fprintf(log, "M %u", g_clock_val);
				for (k = 0; k < 0x6B4; k++)
					fprintf(log, k % 4 == 0 ? " %02X" : "%02X", m68k_read_memory_8(ent + k));
				fputc('\n', log);
			}
		}
		fflush(log);
	}
	m68k_write_memory_32(base + 0x12E, r);
}

/* The spectator's view. A pod whose Mech is destroyed draws the drop bay
 * - nothing but black - until it drops in again, or to the match's end when
 * it is out. Meanwhile the hub asks a live pod for its view ('S', for the
 * next second) and passes it on: the frame as this program keeps it (the
 * camera, every model placed, the Mechs' poses, the sky, ground, light and
 * lamps - not the head-up display, which is its pilot's own), packed into
 * one datagram ('V') ten times a second, some 5 to 20 KB. The pod that is
 * down draws it in place of its own while its own is the bay's. Both ends
 * are the same build, so a frame's fields go as they are kept. */
static struct pod_frame g_spec;		/* the view watched, as the hub passes it on */
static uint32_t g_spec_at, g_view_send_until;
static int g_spec_have;

#define SPEC_MAX 60000
#define SPEC_PUT(p, n) do { if (o + (int)(n) > cap) return 0; memcpy(out + o, (p), (n)); o += (int)(n); } while (0)
static int frame_pack(const struct pod_frame *f, uint8_t *out, int cap)
{
	int o = 0, i, at_n, n = 0, np = f->npose < FRAME_POSES ? f->npose : FRAME_POSES;
	uint32_t ver = 1;

	SPEC_PUT(&ver, 4);
	SPEC_PUT(&f->focal, sizeof f->focal); SPEC_PUT(f->fog, sizeof f->fog);
	SPEC_PUT(&f->other_title, sizeof f->other_title); SPEC_PUT(f->cam, sizeof f->cam);
	SPEC_PUT(&f->sky, sizeof f->sky); SPEC_PUT(f->fill, sizeof f->fill); SPEC_PUT(&f->clock, sizeof f->clock);
	SPEC_PUT(&f->have_ground, sizeof f->have_ground); SPEC_PUT(&f->have_light, sizeof f->have_light);
	SPEC_PUT(f->ground, sizeof f->ground); SPEC_PUT(f->light, sizeof f->light);
	SPEC_PUT(&f->have_sun, sizeof f->have_sun); SPEC_PUT(f->sun, sizeof f->sun);
	i = f->nspot < FRAME_SPOTS ? f->nspot : FRAME_SPOTS;
	SPEC_PUT(&i, sizeof i); SPEC_PUT(f->spot, sizeof f->spot[0] * (size_t)i);
	SPEC_PUT(&np, sizeof np); SPEC_PUT(f->pose, sizeof f->pose[0] * (size_t)np);
	at_n = o;
	SPEC_PUT(&n, sizeof n);
	for (i = 0; i < f->n && i < FRAME_OBJS; i++) {
		uint32_t nv = f->obj[i].nvar < MESH_VARMAX ? f->obj[i].nvar : MESH_VARMAX;
		int pose = f->obj[i].pose < np ? f->obj[i].pose : -1;
		int need = 4 * 4 + 4 * (int)nv + 2 * 4 + 14 * 4;
		if (o + need > cap) break;		/* (as many as fit: the nearest come first) */
		SPEC_PUT(&f->obj[i].entity, 4); SPEC_PUT(&f->obj[i].model, 4); SPEC_PUT(&f->obj[i].arms, 4);
		SPEC_PUT(&nv, 4); SPEC_PUT(f->obj[i].var, 4 * nv);
		SPEC_PUT(&pose, 4); SPEC_PUT(&f->obj[i].ground, 4);
		SPEC_PUT(f->obj[i].rot, 36); SPEC_PUT(f->obj[i].at, 12);
		SPEC_PUT(&f->obj[i].scale, 4); SPEC_PUT(&f->obj[i].stretch, 4);
		n++;
	}
	memcpy(out + at_n, &n, sizeof n);
	return o;
}
#undef SPEC_PUT

#define SPEC_GET(p, sz) do { if (o + (int)(sz) > len) return 0; memcpy((p), in + o, (sz)); o += (int)(sz); } while (0)
static int frame_unpack(struct pod_frame *f, const uint8_t *in, int len)
{
	int o = 0, i, n, ns, np;
	uint32_t ver;

	SPEC_GET(&ver, 4);
	if (ver != 1) return 0;
	SPEC_GET(&f->focal, sizeof f->focal); SPEC_GET(f->fog, sizeof f->fog);
	SPEC_GET(&f->other_title, sizeof f->other_title); SPEC_GET(f->cam, sizeof f->cam);
	SPEC_GET(&f->sky, sizeof f->sky); SPEC_GET(f->fill, sizeof f->fill); SPEC_GET(&f->clock, sizeof f->clock);
	SPEC_GET(&f->have_ground, sizeof f->have_ground); SPEC_GET(&f->have_light, sizeof f->have_light);
	SPEC_GET(f->ground, sizeof f->ground); SPEC_GET(f->light, sizeof f->light);
	SPEC_GET(&f->have_sun, sizeof f->have_sun); SPEC_GET(f->sun, sizeof f->sun);
	SPEC_GET(&ns, sizeof ns);
	if (ns < 0 || ns > FRAME_SPOTS) return 0;
	SPEC_GET(f->spot, sizeof f->spot[0] * (size_t)ns);
	f->nspot = ns;
	SPEC_GET(&np, sizeof np);
	if (np < 0 || np > FRAME_POSES) return 0;
	SPEC_GET(f->pose, sizeof f->pose[0] * (size_t)np);
	f->npose = np;
	SPEC_GET(&n, sizeof n);
	if (n < 0 || n > FRAME_OBJS) return 0;
	for (i = 0; i < n; i++) {
		uint32_t nv;
		SPEC_GET(&f->obj[i].entity, 4); SPEC_GET(&f->obj[i].model, 4); SPEC_GET(&f->obj[i].arms, 4);
		SPEC_GET(&nv, 4);
		if (nv > MESH_VARMAX) return 0;
		f->obj[i].nvar = nv;
		SPEC_GET(f->obj[i].var, 4 * nv);
		SPEC_GET(&f->obj[i].pose, 4); SPEC_GET(&f->obj[i].ground, 4);
		if (f->obj[i].pose >= np) f->obj[i].pose = -1;
		SPEC_GET(f->obj[i].rot, 36); SPEC_GET(f->obj[i].at, 12);
		SPEC_GET(&f->obj[i].scale, 4); SPEC_GET(&f->obj[i].stretch, 4);
	}
	f->n = n;
	f->nhud = 0;
	f->nline = 0;
	f->have_cam = 1;
	return 1;
}
#undef SPEC_GET

static void net_poll(uint32_t now)
{
	static uint8_t buf[65536];	/* (a spectator's view runs to 60 KB) */
	int n;

	if (g_netsock == NET_BAD) return;
	if (!g_net_heard && now - g_net_hello_at >= 50) {
		uint8_t h[2] = { 'H', (uint8_t)g_netnode };
		net_send(h, 2);
		g_net_hello_at = now;
	}
	while ((n = recvfrom(g_netsock, (char *)buf, sizeof buf, 0, NULL, NULL)) > 0) {
		g_net_heard = 1;
		g_net_in++;
		if (buf[0] == 'P' && n > 1) {
			pkt_add_raw(buf + 1, (uint32_t)(n - 1));
#ifdef BATTLEPOD_SDL
			radar_note(buf + 1, (uint32_t)(n - 1), 0);
#endif
		}
		else if (buf[0] == 'R' && n > 1) rx_append(buf + 1, (size_t)(n - 1));
		else if (buf[0] == 'Q') g_net_quit = 1;
		else if (buf[0] == 'S') {
			/* The hub wants this pod's view for the next second. */
			g_view_send_until = g_clock_val + 100;
		}
		else if (buf[0] == 'V' && n > 1) {
			static struct pod_frame in;
			if (frame_unpack(&in, buf + 1, n - 1)) {
				in.seq = g_spec.seq + 1;
				g_spec = in;
				g_spec_at = g_clock_val;
				g_spec_have = 1;
			}
		}
		else if (buf[0] == 'C') {
			/* A line over the top of the view: whom a pilot whose Mech
			 * is down is watching, and when it drops in again. */
			size_t k = (size_t)(n - 1) < sizeof g_caption - 1 ? (size_t)(n - 1) : sizeof g_caption - 1;
			memcpy(g_caption, buf + 1, k);
			g_caption[k] = 0;
		}
		else if (buf[0] == 'W') {
			/* The hub's word to the pilot - the race's result: lines
			 * of text, drawn over the view until the cockpit closes. */
			size_t k = (size_t)(n - 1) < sizeof g_banner - 1 ? (size_t)(n - 1) : sizeof g_banner - 1;
			memcpy(g_banner, buf + 1, k);
			g_banner[k] = 0;
		}
	}
}

/* --rio-port HOST:PORT: the Remote I/O link on UDP, for a cockpit bridge -
 * real hardware, or panel windows in another process.
 *
 *   pod -> bridge  'r' bytes   channel A as transmitted, framed or raw,
 *                              unaltered: the bridge decodes, not the pod
 *                  'H'         hello: every half second until the bridge
 *                              answers, then every five, so a bridge
 *                              started later finds the pod
 *   bridge -> pod  'R' bytes   for channel A's receiver, as --net's 'R'
 *                  'H'         hello: answered 'A', and the stream is sent
 *                              again from the oldest byte the ring holds,
 *                              so a new bridge sees the panel as it stands
 *                  'A'         acknowledge
 * Polled with --net's cadence, every 4096 instructions. docs/api.md. */
static net_sock g_rp_sock = NET_BAD;
static struct sockaddr_in g_rp_to;
static int g_rp_heard;
static uint32_t g_rp_cur, g_rp_hello_at, g_rp_in, g_rp_out;

static int rioport_open(const char *spec)
{
	char host[256];
	const char *colon = strrchr(spec, ':');
	size_t hl;

	if (!colon || (hl = (size_t)(colon - spec)) >= sizeof host) return 0;
	memcpy(host, spec, hl);
	host[hl] = 0;
#ifdef _WIN32
	{
		WSADATA w;
		u_long on = 1;
		if (WSAStartup(MAKEWORD(2, 2), &w)) return 0;
		g_rp_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
		if (g_rp_sock == NET_BAD) return 0;
		ioctlsocket(g_rp_sock, FIONBIO, &on);
	}
#else
	g_rp_sock = socket(AF_INET, SOCK_DGRAM, 0);
	if (g_rp_sock == NET_BAD) return 0;
	fcntl(g_rp_sock, F_SETFL, fcntl(g_rp_sock, F_GETFL) | O_NONBLOCK);
#endif
	memset(&g_rp_to, 0, sizeof g_rp_to);
	g_rp_to.sin_family = AF_INET;
	g_rp_to.sin_port = htons((unsigned short)atoi(colon + 1));
	g_rp_to.sin_addr.s_addr = inet_addr(host[0] ? host : "127.0.0.1");
	return 1;
}

static void rioport_send(const uint8_t *d, int n)
{
	sendto(g_rp_sock, (const char *)d, n, 0, (struct sockaddr *)&g_rp_to, sizeof g_rp_to);
}

static void rioport_poll(uint32_t now)
{
	uint8_t buf[1025];
	uint32_t got;
	int n;

	if (g_rp_sock == NET_BAD) return;
	if (now - g_rp_hello_at >= (g_rp_heard ? 500u : 50u)) {
		buf[0] = 'H';
		rioport_send(buf, 1);
		g_rp_hello_at = now;
	}
	buf[0] = 'r';
	while ((got = rio_since(&g_rp_cur, buf + 1, sizeof buf - 1)) > 0) {
		rioport_send(buf, (int)got + 1);
		g_rp_out++;
	}
	while ((n = recvfrom(g_rp_sock, (char *)buf, sizeof buf, 0, NULL, NULL)) > 0) {
		g_rp_heard = 1;
		g_rp_in++;
		if (buf[0] == 'R' && n > 1) rx_append(buf + 1, (size_t)(n - 1));
		else if (buf[0] == 'H') {
			buf[0] = 'A';
			rioport_send(buf, 1);
			g_rp_cur = g_rio_tx > RIORING ? g_rio_tx - RIORING : 0;	/* replay */
		}
	}
}

/* --realtime: pace the timebase to the wall clock, in hundredths. A bot pod
 * with no window needs it as much as the one a person is flying, or it lives
 * its game many times faster than the pods around it. */
static int g_realtime;

#ifdef _WIN32
#include <windows.h>
#include <mmsystem.h>
#endif
/* The main loop's idle: Get_Event's return with nothing due (see main). */
#ifdef BATTLEPOD_SDL
#define LIVE_ON g_live
#else
#define LIVE_ON 0
#endif
#define IDLE_PC 0x02138F66u
static int g_idle = 1;			/* --no-idle: spin as the 68020 did */

/* Only an empty pass counts: the loop also carries work done a piece at a
 * time - the loader, the audio download - between Get_Event's calls. A pass
 * that came round in fewer than IDLE_PASS instructions did nothing but look,
 * and IDLE_RUN of those in a row is a pod with nothing to do. */
#define IDLE_PASS 1500
#define IDLE_RUN  8
#define IDLE_SKIP 20000		/* instructions a millisecond's pause stands for (~24 M a second) */
static uint64_t g_idle_hits, g_idle_sleeps, g_idle_gap;

static int idle_due(uint64_t step)
{
	static uint64_t last;
	static int run;
	uint64_t gap = step - last;
	last = step;
	if (m68k_get_reg(NULL, M68K_REG_D0) != 0) { run = 0; return 0; }
	g_idle_hits++;
	g_idle_gap += gap < 100000 ? gap : 100000;
	if (gap > IDLE_PASS) { run = 0; return 0; }
	if (++run < IDLE_RUN) return 0;
	g_idle_sleeps++;
	return 1;
}

static void idle_wait(void)
{
#ifdef _WIN32
	static int period;
	if (!period) { timeBeginPeriod(1); period = 1; }
	Sleep(1);
#else
	struct timespec t = { 0, 1000000 };
	nanosleep(&t, NULL);
#endif
}

static uint32_t wall_hundredths(void)
{
#ifdef _WIN32
	return (uint32_t)(GetTickCount64() / 10);
#else
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint32_t)(t.tv_sec * 100 + t.tv_nsec / 10000000);
#endif
}

static void realtime_pace(void)
{
	static int ready;
	static uint32_t base;
	uint32_t w = wall_hundredths();

	if (!ready) {
		/* Every pod on this PC on one clock - the PC's, in hundredths -
		 * not each its own from its boot. A pod takes another's position
		 * broadcast (0xDD, 0x0213BD16) only once its own clock has passed
		 * the time the last one it took was sent (+0x44 against the
		 * thing's +0xA8), so a pod whose clock ran ahead by a second had
		 * every other pod see it stand still for that second and then
		 * leap - a centre's console kept them together. This is the first
		 * pace, before the firmware has run: nothing has read the clock. */
		if (g_clock_addr && w > g_clock_val) {
			g_clock_val = w;
			m68k_write_memory_32(g_clock_addr, g_clock_val);
		}
		base = g_clock_val - w;
		g_clock_rt = 1;
		ready = 1;
	}
	g_clock_wall = base + w;
}

static void net_send_packet(uint32_t node, const uint8_t *d, uint32_t n)
{
	uint8_t buf[2 + 512];
	if (n > 512) n = 512;
	buf[0] = 'P';
	buf[1] = (uint8_t)node;
	memcpy(buf + 2, d, n);
	net_send(buf, (int)n + 2);
	g_net_out++;
#ifdef BATTLEPOD_SDL
	radar_note(d, n, 1);
#endif
}

static uint32_t g_monbase;
static void mon_pkt_arm(uint32_t base, unsigned n);

/* moveq #0,D0 ; suba.l A0,A0 ; rts - returns NULL with Z set, which the
 * firmware's thunks read as "nothing available, no error". */
static const uint8_t MON_STUB_NULL[6] = { 0x70,0x00, 0x91,0xC8, 0x4E,0x75 };

static void mon_slot(uint32_t slot, const uint8_t *code, uint32_t n)
{
	uint32_t at = g_monstub + slot * MON_STUB_SZ, i;
	for (i = 0; i < n; i++) m68k_write_memory_8(at + i, code[i]);
}

static void mon_install(uint32_t base)
{
	uint32_t i;

	ram_add(base, 0x1000);
	g_mon = base;
	g_monstub = base + MON_STUB_OFF;
	g_monbase = base;

	for (i = 0; i < MON_SLOTS; i++) {
		mon_slot(i, MON_STUB_NULL, sizeof MON_STUB_NULL);
		m68k_write_memory_32(base + i * 4, g_monstub + i * MON_STUB_SZ);
	}

	if (!g_npkts) return;
	if (g_clock_addr && g_clock_addr >= base + MON_PKT_OFF &&
	    g_clock_addr < base + MON_PKT_OFF + 4 + sizeof g_pkt[0])
		printf("warning: the clock at %08X is inside the packet buffer "
		       "at %08X and will overwrite packet bytes\n",
		       g_clock_addr, base + MON_PKT_OFF);
	mon_pkt_arm(base, 0);
	g_pkt_next = 1;
	g_pkt_skip = 1;
}

/* Put packet `n` where the firmware will read it. Its header is a word it does
 * not read here, then the body length, then the body - the receive path takes
 * the length from [pkt+2] and the opcode from [pkt+4]. */
static void mon_pkt_arm(uint32_t base, unsigned n)
{
	uint32_t buf = base + MON_PKT_OFF, i;
	uint8_t  ret[10] = { 0x20,0x7C, 0,0,0,0, 0x4A,0x88, 0x4E,0x75 };

	m68k_write_memory_32(buf, g_pktlen[n]);
	for (i = 0; i < g_pktlen[n]; i++)
		m68k_write_memory_8(buf + 4 + i, g_pkt[n][i]);
	ret[2] = (uint8_t)(buf >> 24); ret[3] = (uint8_t)(buf >> 16);
	ret[4] = (uint8_t)(buf >> 8);  ret[5] = (uint8_t)buf;
	mon_slot(MON_SLOT_RECV, ret, sizeof ret);	/* movea.l #buf,A0; tst.l A0; rts */
}

/* One packet per poll, in the order they were given. A mission needs a
 * sequence - a game length, then a mission, then a start - and one packet
 * could never express that. When they run out the NULL stub goes back, which
 * is what tells the firmware the wire is quiet. */
static void mon_recv_polled(void)
{
	/* This runs as the stub is entered, before it executes, so the packet
	 * armed now is the one this poll reads. Arming the next one on the same
	 * poll would overwrite a packet the firmware has not looked at yet -
	 * hence the first poll, which reads what mon_install armed, arms
	 * nothing. The queue can grow while the pod runs (--net), so the next
	 * packet is an index, and a drained queue starts again at zero. */
	g_pkt_delivered++;
	if (g_pkt_skip) { g_pkt_skip = 0; return; }
	if (g_pkt_next < g_npkts) {
		mon_pkt_arm(g_monbase, g_pkt_next++);
		g_pkt_null = 0;
	} else {
		if (!g_pkt_null) mon_slot(MON_SLOT_RECV, MON_STUB_NULL, sizeof MON_STUB_NULL);
		g_pkt_null = 1;
		if (g_net) g_pkt_next = g_npkts = 0;
	}
}

/* --clock: a free-running counter in RAM. The firmware reads 0x02000808 in 336
 * places and writes it nowhere, so the pod's boot monitor maintained it as a
 * timebase. It counts hundredths of a second: a Mech at full throttle moves
 * its chassis' top speed in metres per hundredth per tick, 0.26944 for 97 kph.
 * Without one, every timeout in the game waits forever. */
static uint32_t g_clock_div = 4096, g_clock_val;
/* Live play paces the timebase to the wall clock: the emulator runs far
 * faster than a 68020, and a clock that ticked on instructions alone would
 * run the game many times real speed. The live loop keeps this at the wall
 * clock in hundredths; the timebase may catch up to it and no further. */
static int      g_clock_rt;
static uint32_t g_clock_wall;

static void clock_tick(void)
{
	uint8_t *p;
	uint32_t o;
	if (!g_clock_addr) return;
	p = g_page[g_clock_addr >> PAGE_BITS];
	if (!p) return;
	o = g_clock_addr & (PAGE_SIZE - 1);
	if (g_clock_rt && g_clock_val >= g_clock_wall) return;
	g_clock_val++;
	p[o] = (uint8_t)(g_clock_val >> 24); p[o+1] = (uint8_t)(g_clock_val >> 16);
	p[o+2] = (uint8_t)(g_clock_val >> 8); p[o+3] = (uint8_t)g_clock_val;
}

/* --tick: return a counter that advances on every read. Enough to satisfy a
 * "poll this until it changes" handshake with a device we do not emulate yet,
 * which is how you walk past one blocker to find the next. */
#define MAXTICK 8
static uint32_t g_tick_addr[MAXTICK], g_tick_val[MAXTICK];
static int      g_ntick;

/* --poke: unmapped reads at ADDR return a fixed value. Enough to stand in for
 * a device that only has to answer one question, such as the renderer's
 * "I am up" word. */
#define MAXPOKE 16
static uint32_t g_poke_addr[MAXPOKE], g_poke_val[MAXPOKE];
static int      g_npoke;

static int poke_take(uint32_t addr, unsigned *out)
{
	int i;
	for (i = 0; i < g_npoke; i++)
		if (g_poke_addr[i] == addr) { *out = g_poke_val[i]; return 1; }
	return 0;
}

static int tick_take(uint32_t addr, unsigned *out)
{
	int i;
	for (i = 0; i < g_ntick; i++)
		if (g_tick_addr[i] == addr) { *out = ++g_tick_val[i]; return 1; }
	return 0;
}

static void note(uint32_t addr, int size, int is_write, uint32_t val)
{
	uint32_t h = (addr * 2654435761u) & (HITCAP - 1);
	uint8_t  sz = (size == 1) ? 1 : (size == 2) ? 2 : 4;

	if (is_write) g_writes_total++; else g_reads_total++;
	g_note_flag = 1;
	g_note_addr = addr;
	if (!is_write && size == 4 && (addr & 3) == 0 &&
	    addr >= g_vbr && addr < g_vbr + 0x400) g_vector_hit = addr;

	for (;;) {
		Hit *e = &g_hit[h];
		if (!e->used) {
			if (g_nhit >= HITCAP / 2) { g_hit_dropped++; return; }
			e->used = 1;
			e->addr = addr;
			e->first_pc = m68k_get_reg(NULL, M68K_REG_PPC);
			g_nhit++;
		} else if (e->addr != addr) {
			h = (h + 1) & (HITCAP - 1);
			continue;
		}
		e->sizes |= sz;
		if (is_write) { e->writes++; e->last_write = val; e->wrote = 1; }
		else          { e->reads++; }
		return;
	}
}


/* ------------------------------------------------------------ renderer stub */

/* The TMS340 renderer publishes a comm block: the 68020 reads its address from
 * 0x3FFFFFB8 (a TI byte address, +0x20000000 to reach it), posts a command by
 * writing the queue then setting [block+4], and waits for 0x3FFFFFBC to read
 * back 0x31415926. This stands in for the renderer: it acknowledges every
 * command immediately and records what was written, which is how the command
 * protocol gets documented without emulating the TMS340 first. */

#define RSTUB_WINDOW  0x10000
#define RSTUB_MAGIC   0x31415926u
#define RSTUB_PTR     0x3FFFFFB8u	/* comm block pointer, TI byte address */
#define RSTUB_FLAG    0x3FFFFFBCu	/* renderer-ready / command-done word   */
#define TI_TO_68K     0x20000000u

/* Renderer heap. Commands ask the renderer to allocate; a bump allocator over
 * a mapped slice of the TI window is enough to let the resource loader run.
 * ponytail: never freed - the boot path only allocates. */
#define RSTUB_HEAP_68K 0x30000000u
#define RSTUB_HEAP_LEN 0x01000000u

/* The renderer's own memory has to be real: R.BIN is uploaded into it, and the
 * firmware reads a fixed error block out of the top of it. Left unmapped, that
 * block reads as open bus and the firmware reports "TI ERROR!". */
#define RSTUB_TI_BASE  0x3FC00000u
#define RSTUB_TI_LEN   0x00400000u

#define RS_OP_RESET  1
#define RS_OP_ALLOC  2
#define RS_OP_RENDER 6

/* The audio board is a ring the 68020 fills and the DSP drains. The producer
 * at 0x02149190 computes next = (head + 4) & 0x7C and spins while the tail
 * equals it - the FIFO-full test. With no board on the other side the tail
 * never moves, so the download of btAudio.dld's quarter-million longwords
 * never finishes and the boot hangs there.
 *
 * A board that drains as fast as it is filled is one line: whatever the 68020
 * writes to the head, write to the tail as well. That is not a cheat about
 * timing - it is the fastest a real board could be - but it does mean nothing
 * here plays a sound. */
#define ASTUB_SIG   0x55000000u		/* +0x00, the top byte the ROM checks */
#define ASTUB_LEN   0x200u		/* the ring, then eight 20-byte voices from +0x90 */

static uint32_t g_astub;		/* 68k base of the audio board, 0 = off */

/* Every longword the 68020 pushes to the audio board, BATTLEPOD_AUDIOLOG=FILE
 * (%d the node): the pod's clock, the caller's pc and the word. */
static void astub_push(uint32_t w)
{
	static FILE *f;
	static int tried;
	if (!tried) {
		const char *path = getenv("BATTLEPOD_AUDIOLOG");
		tried = 1;
		if (path) {
			char p[512];
			snprintf(p, sizeof p, path, g_netnode);
			f = fopen(p, "w");
		}
	}
	if (f) fprintf(f, "%u %08X %08X\n", g_clock_val, m68k_get_reg(NULL, M68K_REG_PPC), w);
}

static uint32_t g_rstub;		/* 68k address of the comm block, 0 = off */
static uint32_t g_rsheap = RSTUB_HEAP_68K - TI_TO_68K;	/* next free, TI byte address */
static uint32_t g_rshandle;
static int      g_rscmd;
static char     g_rslog[262144];
static size_t   g_rsloglen;

static int g_rsquiet;		/* walking a list only to capture it */

static void rslog(const char *fmt, ...)
{
	va_list ap;
	int n;
	if (g_rsquiet) return;
	if (g_rsloglen + 256 >= sizeof g_rslog) return;
	va_start(ap, fmt);
	n = vsnprintf(g_rslog + g_rsloglen, sizeof g_rslog - g_rsloglen, fmt, ap);
	va_end(ap);
	if (n > 0) g_rsloglen += (size_t)n;
}

static uint32_t rs_get(uint32_t off)
{
	uint8_t *p = g_page[(g_rstub + off) >> PAGE_BITS];
	uint32_t o = (g_rstub + off) & (PAGE_SIZE - 1);
	return ((uint32_t)p[o] << 24) | ((uint32_t)p[o+1] << 16) |
	       ((uint32_t)p[o+2] << 8) | p[o+3];
}

static void rs_put(uint32_t off, uint32_t v)
{
	uint8_t *p = g_page[(g_rstub + off) >> PAGE_BITS];
	uint32_t o = (g_rstub + off) & (PAGE_SIZE - 1);
	p[o] = (uint8_t)(v >> 24); p[o+1] = (uint8_t)(v >> 16);
	p[o+2] = (uint8_t)(v >> 8); p[o+3] = (uint8_t)v;
}

/* A display list is a flat array of big-endian longwords with a leading count,
 * copied verbatim into the renderer's memory, and opcode 6 hands over where it
 * landed. The record shapes come from the two emitters in the ROM that build
 * them - 0x0214465C and 0x02144724 - not from watching the wire, because a
 * cockpit that has not started a game never sends one.
 *
 * Record 8 is a viewport; its width, height and centre are derived from its
 * corners by the emitter, which is what identifies it. Record 1 draws an
 * object and carries twelve IEEE singles - four rows of three, a rotation and
 * a translation - so the transform is the renderer's coprocessor's job, not the
 * 68020's. */
static float as_float(uint32_t v)
{
	float f;
	memcpy(&f, &v, sizeof f);
	return f;
}

static uint32_t (*g_dl_read)(uint32_t) = m68k_read_memory_32;

static uint32_t dl_word(uint32_t ti_byte_addr, uint32_t i)
{
	return g_dl_read(ti_byte_addr + TI_TO_68K + i * 4);
}

/* Inside an object record, after its 35-longword header, comes a stream of
 * items. Their opcodes step by 0x20 because the renderer uses the opcode
 * *directly* as a bit offset into its dispatch table at 0xFE0229E0 - one
 * longword every 32 bits - and then JUMPs. Twenty-five entries there; the
 * 68020 has an emitter for each. These lengths are the emitters' own, in
 * longwords including the opcode. Zero means the item carries a string and
 * runs until its terminator. */
static const uint8_t g_item_len[25] = {
	1, 1, 8, 2, 1, 1, 1, 1,		/* 0x000 .. 0x0E0 */
	3, 3, 3, 4, 2, 3, 2, 0,		/* 0x100 .. 0x1E0 */
	0, 2, 2, 6, 1, 1, 11, 1,	/* 0x200 .. 0x2E0 */
	1				/* 0x300          */
};

/* Strings are copied into the list a longword at a time with the bytes
 * reversed, which is what makes them read correctly on a little-endian TI. */
static uint32_t dl_string(uint32_t ti_byte_addr, uint32_t at, uint32_t room,
			  char *out, size_t cap)
{
	uint32_t n = 0, i;
	size_t o = 0;
	while (n < room) {
		uint32_t v = dl_word(ti_byte_addr, at + n++);
		for (i = 0; i < 4; i++) {
			char c = (char)(v >> (i * 8));
			if (!c) { out[o < cap ? o : cap - 1] = 0; return n; }
			if (o + 1 < cap) out[o++] = c;
		}
	}
	out[o < cap ? o : cap - 1] = 0;
	return n;
}

static uint8_t g_fill[3];		/* the renderer's $160 colour: its state */

/* Returns the longwords the stream took, its $000 included - which can be more
 * than the record holding it says (Red Planet's say 255 of 463). */
static uint32_t dl_items(uint32_t ti_byte_addr, uint32_t at, uint32_t room)
{
	int guard = 0, x = 0, y = 0;
	uint32_t start = at;
	while (room && guard++ < 2048) {
		uint32_t op = dl_word(ti_byte_addr, at), len;
		if (op & 0x1F || op > 0x300) {
			rslog("        item $%X unknown; stopping\n", op);
			return at - start;
		}
		len = g_item_len[op / 0x20];
		{
			/* BATTLEPOD_ITEMLOG=FILE: each item kind the first time it
			 * comes and how often (every 3000 lists), and each string
			 * once - what the pod puts on its screen, for checking
			 * what we draw against it. %d is the node. */
			static FILE *il;
			static int tried;
			static uint32_t seen[25], lists;
			const char *path = getenv("BATTLEPOD_ITEMLOG");
			if (path && !tried) {
				char p[512];
				tried = 1;
				snprintf(p, sizeof p, path, g_netnode);
				il = fopen(p, "w");
			}
			if (il) {
				if (!seen[op / 0x20]++) {
					uint32_t k;
					fprintf(il, "new item $%03X at list %d:", op, g_frames_walked);
					for (k = 1; len && k < len && k < room; k++)
						fprintf(il, " %08X", dl_word(ti_byte_addr, at + k));
					fputc('\n', il);
				}
				if (op == 0 && (uint32_t)g_frames_walked >= lists + 3000) {
					int k;
					lists = (uint32_t)g_frames_walked;
					fprintf(il, "counts at list %u:", lists);
					for (k = 0; k < 25; k++) if (seen[k]) fprintf(il, " $%03X=%u", k * 0x20, seen[k]);
					fputc('\n', il);
				}
				if (op == 0x240 && room > 1) {
					static uint8_t idseen[4096];
					uint32_t id = dl_word(ti_byte_addr, at + 1);
					if (id < 4096 && !idseen[id]++)
						fprintf(il, "picture %u at list %d at (%d,%d)\n", id, g_frames_walked, x, y);
				}
				if (len == 0) {
					static char said[256][48];
					static int nsaid;
					char text[48];
					int k;
					dl_string(ti_byte_addr, at + 1, room - 1, text, sizeof text);
					for (k = 0; k < nsaid && strcmp(said[k], text); k++) ;
					if (k == nsaid && nsaid < 256) {
						snprintf(said[nsaid++], 48, "%s", text);
						fprintf(il, "string $%03X at list %d at (%d,%d): \"%s\"\n",
							op, g_frames_walked, x, y, text);
					}
				}
				fflush(il);
			}
		}
		if (len == 0) {
			char text[128];
			uint32_t used = dl_string(ti_byte_addr, at + 1, room - 1,
						  text, sizeof text);
			rslog("        item $%03X \"%s\"\n", op, text);
			len = 1 + used;
		} else {
			uint32_t k;
			rslog("        item $%03X", op);
			/* The lengths are known and the meanings are not, so
			 * print the payload: a shape id or a small integer is
			 * recognisable where a bare length is not. */
			for (k = 1; k < len && k < room; k++) {
				uint32_t v = dl_word(ti_byte_addr, at + k);
				if (v > 0x30000000u && v < 0x50000000u)
					rslog("  %.4f", as_float(v));
				else
					rslog("  %u", v);
			}
			rslog("\n");
		}
		if (op == 0) return at - start + 1;
		if (len > room) return at - start;
		/* $100 x y sets a screen position; $240 id draws there. */
		if (op == 0x2C0 && len >= 2) {
			g_frame_cur.sky = dl_word(ti_byte_addr, at + 1);
			if (len >= 8) {
				int c;
				for (c = 0; c < 3; c++)
					g_frame_cur.ground[c] = as_float(dl_word(ti_byte_addr, at + 5 + c));
				g_frame_cur.have_ground = 1;
			}
		} else if (op == 0x160 && len >= 4) {
			/* $160 r g b: the colour the screen is filled with -
			 * by $020 now (a hit's flash, the boot's black), and
			 * where nothing is drawn (the drop bay's shaft). */
			int c;
			for (c = 0; c < 3; c++) {
				float v = as_float(dl_word(ti_byte_addr, at + 1 + c));
				g_fill[c] = (uint8_t)(v <= 0 ? 0 : v >= 1 ? 255 : v * 255.0f);
			}
			memcpy(g_frame_cur.fill, g_fill, 3);
		} else if (op == 0x020 && g_frame_cur.nhud < FRAME_HUD) {
			int h = g_frame_cur.nhud++;
			g_frame_cur.hud[h].id = HUD_FILL;
			memcpy(g_frame_cur.hud[h].rgb, g_fill, 3);
		} else if (op == 0x100 && len >= 3) {
			x = (int)dl_word(ti_byte_addr, at + 1);
			y = (int)dl_word(ti_byte_addr, at + 2);
		} else if (op == 0x1A0 && len >= 3) {
			int x1 = (int)dl_word(ti_byte_addr, at + 1), y1 = (int)dl_word(ti_byte_addr, at + 2);
			if (g_frame_cur.nline < FRAME_LINES) {
				int l = g_frame_cur.nline++;
				g_frame_cur.line[l].x0 = (int16_t)x; g_frame_cur.line[l].y0 = (int16_t)y;
				g_frame_cur.line[l].x1 = (int16_t)x1; g_frame_cur.line[l].y1 = (int16_t)y1;
				memcpy(g_frame_cur.line[l].rgb, g_fill, 3);
			}
			x = x1;
			y = y1;
		} else if (op == 0x240 && len >= 2 && g_frame_cur.nhud < FRAME_HUD) {
			int h = g_frame_cur.nhud++;
			g_frame_cur.hud[h].x = x;
			g_frame_cur.hud[h].y = y;
			g_frame_cur.hud[h].id = dl_word(ti_byte_addr, at + 1);
		}
		at += len;
		room -= len;
	}
	return at - start;
}


/* The crosshair: what is under it. A list's camera record carries pick
 * queries (screen X, Y), and the pod's TI answered each as it drew - the
 * entity drawn at that pixel (0: none), the $480 tag of the polygon there,
 * and where that was in the list's space (DEVICES.md, pick queries). After
 * the frame 0x0213A41A reads query 0 into the pilot's target record (+0x67C
 * on a Mech): the entity, the part, the range, the point. Everything that
 * fires reads that record - a laser damages its entity, a missile homes on
 * it (0x0215A9B4, 0x02137888) - so a pod whose picks go unanswered has no
 * target ever: its lasers hit nothing and its missiles fly blind.
 *
 * The TI's answer was a pixel of the drawn frame; this one is a ray, so a
 * pod that draws nothing (the CPU pilots') answers too: from the camera
 * through the pixel (as 0x0213A41A turns it back: (x - 240, 180 - y, focal)
 * through the camera's rows) to the nearest Mech or racer in the list,
 * each taken as an upright cylinder at its origin. The part is the hit
 * location where the ray meets it - foot, leg, hips, an arm, a torso
 * front or rear - tagged as the models tag their polygons (1-21,
 * RENDERING.md). BATTLEPOD_PICK=0: unanswered, as before. */
static uint32_t g_pick_ti, g_pick_at, g_pick_n;

/* Something solid between the eye and the Mech the crosshair found? On the
 * pod the TI answered with what it drew at the pixel, so a building or a
 * ridge in front was what was hit; a ray must look for them. Each object of
 * the list's ground (type 4: buildings, rocks, the land's pieces) is taken
 * into its own model's terms - its rows, its scale, its stretch, as
 * ras_to_world places it - and the ray tried against the sphere the model
 * states and then, if it passes through that, against the model's faces as
 * the renderer would draw them (mesh_eval, its variables and distance).
 * Any face nearer than the Mech (by more than half a metre) blocks it.
 * Checked against the frame drawn and its depth at the crosshair
 * (BATTLEPOD_OCCLCHECK, pick_answer): on Urbana and Light City 438 of 440
 * agreed, none blocked that was clear.
 * BATTLEPOD_OCCLUDE=0: nothing blocks. */
static int pick_blocked(const float *eye, const float *d, float tmax)
{
	static struct mesh pm;
	static int on = -1;
	int i;

	if (on < 0) { const char *e = getenv("BATTLEPOD_OCCLUDE"); on = !(e && *e == '0'); }
	if (!on) return 0;
	for (i = 0; i < g_frame_cur.n; i++) {
		const float *r = g_frame_cur.obj[i].rot, *at = g_frame_cur.obj[i].at;
		float s = g_frame_cur.obj[i].scale > 0.0f ? g_frame_cur.obj[i].scale : 1.0f;
		float st = g_frame_cur.obj[i].stretch, rel[3], lo[3], ld[3], reach;
		const uint8_t *data;
		uint32_t len, w;
		int k, pi;

		if (!g_frame_cur.obj[i].ground) continue;
		/* (not the Mechs' shadows: the pod sends one at each Mech's feet,
		 * a ground object like any other but numbered from 1000 - model 85;
		 * the buildings and the land's pieces are numbered below) */
		if (g_frame_cur.obj[i].entity >= 1000) continue;
		data = res_bytes(g_frame_cur.obj[i].model, &len);
		if (!data || len < 0x58) continue;
		for (k = 0; k < 3; k++) rel[k] = eye[k] - at[k];
		for (k = 0; k < 3; k++) {
			lo[k] = (rel[0] * r[k * 3] + rel[1] * r[k * 3 + 1] + rel[2] * r[k * 3 + 2]) / s;
			ld[k] = (d[0] * r[k * 3] + d[1] * r[k * 3 + 1] + d[2] * r[k * 3 + 2]) / s;
		}
		if (st != 0.0f) { lo[2] /= st; ld[2] /= st; }
		/* the sphere it states (header word 15: its reach from its origin),
		 * a metre wider; in its own terms, so its scale is already out */
		w = (uint32_t)data[15 * 4] << 24 | (uint32_t)data[15 * 4 + 1] << 16 |
		    (uint32_t)data[15 * 4 + 2] << 8 | data[15 * 4 + 3];
		memcpy(&reach, &w, 4);
		if (reach > 0.0f && reach < 1e5f) {
			float dd = ld[0] * ld[0] + ld[1] * ld[1] + ld[2] * ld[2], tc, m2, rr2 = (reach + 1.0f) * (reach + 1.0f);
			tc = -(lo[0] * ld[0] + lo[1] * ld[1] + lo[2] * ld[2]) / dd;
			if (tc < 0.0f) tc = 0.0f;
			if (tc > tmax) tc = tmax;
			m2 = (lo[0] + ld[0] * tc) * (lo[0] + ld[0] * tc) + (lo[1] + ld[1] * tc) * (lo[1] + ld[1] * tc) +
			     (lo[2] + ld[2] * tc) * (lo[2] + ld[2] * tc);
			if (m2 > rr2) continue;
		}
		{
			uint32_t zero[MESH_VARMAX] = { 0 };
			struct mesh_env env;
			env.var = g_frame_cur.obj[i].nvar ? g_frame_cur.obj[i].var : zero;
			env.nvar = (int)g_frame_cur.obj[i].nvar;
			env.dist = sqrtf(rel[0] * rel[0] + rel[1] * rel[1] + rel[2] * rel[2]);
			env.find = res_bytes;
			env.inst = NULL;
			env.ninst = 0;
			mesh_eval(&pm, data, len, &env);
		}
		for (pi = 0; pi < pm.npoly; pi++) {
			const struct mesh_poly *p = &pm.poly[pi];
			int n = p->n < MESH_PIDX ? p->n : MESH_PIDX, j;
			if (n < 3 || p->v[0] >= MESH_VERTS || !pm.vset[p->v[0]]) continue;
			for (j = 1; j + 1 < n; j++) {		/* a fan of triangles: Moller-Trumbore */
				int a = p->v[0], bb = p->v[j], c = p->v[j + 1];
				float e1[3], e2[3], pv[3], tv[3], qv[3], det, u, v, t;
				if (bb >= MESH_VERTS || c >= MESH_VERTS || !pm.vset[bb] || !pm.vset[c]) continue;
				e1[0] = pm.vx[bb] - pm.vx[a]; e1[1] = pm.vy[bb] - pm.vy[a]; e1[2] = pm.vz[bb] - pm.vz[a];
				e2[0] = pm.vx[c] - pm.vx[a]; e2[1] = pm.vy[c] - pm.vy[a]; e2[2] = pm.vz[c] - pm.vz[a];
				pv[0] = ld[1] * e2[2] - ld[2] * e2[1]; pv[1] = ld[2] * e2[0] - ld[0] * e2[2]; pv[2] = ld[0] * e2[1] - ld[1] * e2[0];
				det = e1[0] * pv[0] + e1[1] * pv[1] + e1[2] * pv[2];
				if (fabsf(det) < 1e-12f) continue;
				tv[0] = lo[0] - pm.vx[a]; tv[1] = lo[1] - pm.vy[a]; tv[2] = lo[2] - pm.vz[a];
				u = (tv[0] * pv[0] + tv[1] * pv[1] + tv[2] * pv[2]) / det;
				if (u < 0.0f || u > 1.0f) continue;
				qv[0] = tv[1] * e1[2] - tv[2] * e1[1]; qv[1] = tv[2] * e1[0] - tv[0] * e1[2]; qv[2] = tv[0] * e1[1] - tv[1] * e1[0];
				v = (ld[0] * qv[0] + ld[1] * qv[1] + ld[2] * qv[2]) / det;
				if (v < 0.0f || u + v > 1.0f) continue;
				t = (e2[0] * qv[0] + e2[1] * qv[1] + e2[2] * qv[2]) / det;
				if (t > 1e-3f && t < tmax - 0.5f / sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2])) {
					if (getenv("BATTLEPOD_PICKLOG"))
						printf("pick blocked by model %u at %.1f of %.1f\n", g_frame_cur.obj[i].model,
						       t * sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]),
						       tmax * sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2])), fflush(stdout);
					return 1;
				}
			}
		}
	}
	return 0;
}

static int pick_on(void)
{
	static int on = -1;
	if (on < 0) { const char *e = getenv("BATTLEPOD_PICK"); on = !(e && *e == '0'); }
	return on;
}

static void pick_answer(void)
{
	int on = pick_on();
	uint32_t k;
	const float *c = g_frame_cur.cam;
	float f = g_frame_cur.focal;
	int rp = g_frame_cur.other_title;
	/* Upright cylinders. The list's up is -y: a Mech's origin is at its
	 * hips - its posed body, as drawn, from 5.5 m above it to 4.1-4.6 below
	 * (the feet), 4.9-5.9 m out at the widest with its arms (BATTLEPOD_MECHBOX
	 * measured it); a racer is small (its collision box 2.8 x 6.4 x 2.4).
	 * (A first guess, 6.8 up and 7.2 down, reached 3 m into the ground: a
	 * crosshair on the ground before a Mech was a hit, and the game drew the
	 * shot there - at its feet.)
	 * BATTLEPOD_PICK_DIMS=radius,top,bottom (from the origin, -y up). */
	float rad = rp ? 3.0f : 4.0f, top = rp ? -1.9f : -5.6f, bot = rp ? 0.6f : 4.4f;

	{
		const char *e = getenv("BATTLEPOD_PICK_DIMS");
		if (e) sscanf(e, "%f,%f,%f", &rad, &top, &bot);
	}
	if (!on || !g_pick_n || !g_frame_cur.have_cam || !(f > 1.0f)) return;
	for (k = 0; k < g_pick_n; k++) {
		uint32_t q = g_pick_at + k * 7, best_e = 0, part = 0;
		float sx = (float)(int32_t)dl_word(g_pick_ti, q) - 240.0f;
		float sy = 180.0f - (float)(int32_t)dl_word(g_pick_ti, q + 1);
		float d[3], best = 1e30f, hit[3] = { 0, 0, 0 };
		int i, j, bi = -1;

		for (j = 0; j < 3; j++) d[j] = c[j] * sx / f + c[3 + j] * sy / f + c[6 + j];
		for (i = 0; i < g_frame_cur.n; i++) {
			const float *o = g_frame_cur.obj[i].at;
			float px = c[9] - o[0], py = c[10] - o[1], pz = c[11] - o[2];
			float a = d[0] * d[0] + d[2] * d[2], b = 2 * (px * d[0] + pz * d[2]);
			float cc = px * px + pz * pz - rad * rad, disc, t0, t1, ty0, ty1, t;

			/* Mechs and racers only: they are the low entities (a pod's
			 * node; the pool above holds shots, wrecks and smoke, 900 and
			 * up - a pilot's own shots leaving would be "hit") */
			if (g_frame_cur.obj[i].ground || !g_frame_cur.obj[i].entity || g_frame_cur.obj[i].entity >= 100) continue;
			if (px * px + pz * pz < 36.0f) continue;		/* (the pilot's own) */
			if (a < 1e-9f) continue;
			disc = b * b - 4 * a * cc;
			if (disc < 0) continue;
			t0 = (-b - sqrtf(disc)) / (2 * a); t1 = (-b + sqrtf(disc)) / (2 * a);
			if (fabsf(d[1]) < 1e-9f) {
				if (py < top || py > bot) continue;
				ty0 = -1e30f; ty1 = 1e30f;
			} else {
				ty0 = (top - py) / d[1]; ty1 = (bot - py) / d[1];
				if (ty0 > ty1) { float s2 = ty0; ty0 = ty1; ty1 = s2; }
			}
			if (ty0 > t0) t0 = ty0;
			if (ty1 < t1) t1 = ty1;
			if (t0 > t1 || t1 <= 0) continue;
			t = t0 > 0 ? t0 : t1;
			if (t < best) { best = t; bi = i; }
		}
		if (bi >= 0 && !rp) {
			int blk = pick_blocked(c + 9, d, best);
			if (getenv("BATTLEPOD_OCCLCHECK")) {
				/* (the test: the frame drawn as the pod's TI drew it and the
				 * depth at the crosshair's pixel - something drawn 3 m or more
				 * before the Mech is in the way; d's forward part is 1, so
				 * the ray's t is the view's depth) */
				static struct raster ck;
				static int every, agree, missed, extra;
				int models, px = (int)sx + 240, py = 180 - (int)sy;
				if (++every % 10 == 0 && px >= 0 && py >= 0 && px < RAS_W && py < RAS_H) {
					float z;
					int front;
					frame_draw(&ck, &g_frame_cur, &models, 0);
					z = ck.z[py * RAS_W + px];
					front = z < best - 3.0f;
					if (front == blk) agree++; else if (front) missed++; else extra++;
					printf("occlcheck: agree %d, in front but not blocked %d, blocked but clear %d (z %.1f, Mech %.1f, blocked %d)\n",
					       agree, missed, extra, z, best, blk), fflush(stdout);
				}
			}
			if (blk) bi = -1;	/* (a building or the land between: no target) */
		}
		if (bi >= 0) {
			const float *o = g_frame_cur.obj[bi].at, *r = g_frame_cur.obj[bi].rot;
			float lx, ly, lz, side, front, hf;
			for (j = 0; j < 3; j++) hit[j] = c[9 + j] + d[j] * best;
			lx = hit[0] - o[0]; ly = hit[1] - o[1]; lz = hit[2] - o[2];
			hf = (bot - ly) / (bot - top);		/* 0 at the feet, 1 at the head */
			/* its own across and ahead: the first and third rows of its
			 * rotation, as the list carries the camera's */
			side = (lx * r[0] + ly * r[1] + lz * r[2]) / rad;
			front = -(lx * r[6] + ly * r[7] + lz * r[8]);	/* (its third row points back: facing Mechs were hit in the rear) */
			best_e = g_frame_cur.obj[bi].entity;
			if (rp) part = 1;
			else if (hf < 0.12f) part = side < 0 ? 1 : 2;			/* feet */
			else if (hf < 0.32f) part = side < 0 ? 3 : 4;			/* lower legs */
			else if (hf < 0.50f) part = side < 0 ? 5 : 6;			/* upper legs */
			else if (hf < 0.58f) part = 7;					/* hips */
			else if (side < -0.6f) part = 8;				/* left arm */
			else if (side > 0.6f) part = 9;					/* right arm */
			else if (front >= 0)
				part = side < -0.2f ? 12 : side > 0.2f ? 14 : hf < 0.7f ? 15 : 13;
			else
				part = side < -0.2f ? 20 : side > 0.2f ? 21 : hf < 0.7f ? 19 : 16;
		}
		m68k_write_memory_32(g_pick_ti + TI_TO_68K + (q + 2) * 4, best_e);
		m68k_write_memory_32(g_pick_ti + TI_TO_68K + (q + 3) * 4, part);
		for (j = 0; j < 3; j++) {
			uint32_t v;
			memcpy(&v, &hit[j], 4);
			m68k_write_memory_32(g_pick_ti + TI_TO_68K + (q + 4 + j) * 4, best_e ? v : 0);
		}
		if (getenv("BATTLEPOD_PICKLOG") && best_e)		/* (each hit, to stdout) */
			printf("pick (%d,%d): entity %u part %u at %.1f m\n", (int)sx + 240, 180 - (int)sy, best_e, part, best), fflush(stdout);
	}
}

static void rstub_dlist(uint32_t ti_byte_addr)
{
	/* Two longwords of header - the count and one more - then the records
	 * (the renderer's walker, 0xFE009EE0: ADDI #$40 before the first). */
	uint32_t count = dl_word(ti_byte_addr, 0), at = 2;
	int records = 0;

	rslog("  display list at TI %08X: %u longwords\n", ti_byte_addr, count);
	{
		/* BATTLEPOD_LISTRAW=FILE: lists 900 to 905 word by word, for
		 * reading their layout against the renderer's own walker. */
		static FILE *rf;
		static int tried, n;
		const char *path = getenv("BATTLEPOD_LISTRAW");
		if (path && !tried) { char p[512]; tried = 1; snprintf(p, sizeof p, path, g_netnode); rf = fopen(p, "w"); }
		if (rf && ++n >= 900 && n <= 905 && count < 0x4000) {
			uint32_t k;
			fprintf(rf, "list %d count %u\n", n, count);
			for (k = 0; k <= count + 2; k++) fprintf(rf, "%u %08X\n", k, dl_word(ti_byte_addr, k));
			fflush(rf);
		}
	}
	if (g_frame_cur.have_cam && g_frame_cur.sky && g_netsock != NET_BAD && g_clock_val < g_view_send_until) {
		/* (asked for this pod's view: with every list, up to twenty a second) */
		static uint32_t sent_at;
		static uint8_t pk[SPEC_MAX + 2];
		if (g_clock_val - sent_at >= 5 || g_clock_val < sent_at) {
			int len = frame_pack(&g_frame_cur, pk + 2, SPEC_MAX);
			if (len > 0) {
				pk[0] = 'V';
				pk[1] = (uint8_t)g_netnode;
				net_send(pk, len + 2);
			}
			sent_at = g_clock_val;
		}
	}
	if (g_frame_cur.have_cam && !g_frame_cur.other_title && g_spec_have && g_clock_val - g_spec_at < 50) {
		/* This pod's Mech is down - the hub passes a view on only then,
		 * and stops as it drops in again: that view instead of its own,
		 * while it comes. (Not only while it draws the bay: down, it
		 * mostly draws an empty sky.) */
		int seq = g_frame_cur.seq;
		g_frame_latest = g_spec;
		g_frame_latest.seq = seq;
		{
			static int shown;
			if (shown++ % 20 == 0)
				printf("spectating: %d frames drawn from the %d views passed on (%d models in the last)\n",
				       shown, g_spec.seq, g_spec.n), fflush(stdout);
		}
	} else
	if (g_frame_cur.have_cam) g_frame_latest = g_frame_cur;
	/* Shots last one list: note them on every list, drawn or not. */
	if (g_frame_cur.have_cam && g_fx_on) fx_note(&g_frame_cur);
	/* --frame-out's list: the last one that placed a model, whole now. */
	if (g_frame_keep) g_frame_last = g_frame_cur;
	g_frame_keep = 0;
	memset(&g_frame_cur, 0, sizeof g_frame_cur);
	g_pick_n = 0;
	memcpy(g_frame_cur.fill, g_fill, 3);
	g_frame_cur.clock = g_clock_val;
	g_frame_cur.seq = ++g_frames_walked;
	/* The ROM's title selector (GAMES.md): non-zero once a class 12 racer
	 * has been built, and then the list is Red Planet's. */
	g_frame_cur.other_title = m68k_read_memory_32(0x021B74B2u) != 0;
	if (count == 0 || count > 0x40000) {
		rslog("    implausible length, not walked\n");
		return;
	}
	while (at < count + 1 && records < 4096) {
		uint32_t type = dl_word(ti_byte_addr, at);
		/* A negative type ends the list (0xFE009F10: JRN). What looked like
		 * a separator after the first record was the -1 closing the type 2
		 * record's list of indices, read one word out of step; past the
		 * true end lie the remains of longer lists before, which read as
		 * records of types no renderer has - 24, 416 - and cost the rest
		 * of the frame. */
		if (type & 0x80000000u) {
			rslog("    end\n");
			break;
		}
		/* The renderer's walker skips the type and length, then takes the
		 * length in longwords as what follows - so a record is 2 + len. */
		uint32_t len = 2 + dl_word(ti_byte_addr, at + 1);
		records++;
		/* BATTLEPOD_LISTLOG=FILE: every record of every list, raw - the
		 * list, the pod's clock, the type, the length, its first words.
		 * %d in FILE is the pod's node. For reading what a list carries. */
		{
			static FILE *ll;
			static int tried;
			const char *path = getenv("BATTLEPOD_LISTLOG");
			if (path && !tried) {
				char p[512];
				tried = 1;
				snprintf(p, sizeof p, path, g_netnode);
				ll = fopen(p, "w");
			}
			if (ll) {
				uint32_t k;
				fprintf(ll, "%d %u %u %u", g_frames_walked, g_clock_val, type, len);
				for (k = 2; k < len && k < 200 && at + k < count + 1; k++)
					fprintf(ll, " %X", dl_word(ti_byte_addr, at + k));
				fputc('\n', ll);
			}
		}
		if (type == 8) {
			rslog("    viewport  (%d,%d)-(%d,%d)  %dx%d  centre (%d,%d)\n",
			      (int)dl_word(ti_byte_addr, at + 2), (int)dl_word(ti_byte_addr, at + 3),
			      (int)dl_word(ti_byte_addr, at + 4), (int)dl_word(ti_byte_addr, at + 5),
			      (int)dl_word(ti_byte_addr, at + 6), (int)dl_word(ti_byte_addr, at + 7),
			      (int)dl_word(ti_byte_addr, at + 8), (int)dl_word(ti_byte_addr, at + 9));
		} else if (type == 1) {
			int r, c;
			for (r = 0; r < 12; r++)
				g_frame_cur.cam[r] = as_float(dl_word(ti_byte_addr, at + 2 + r));
			g_frame_cur.have_cam = 1;
			g_frame_cur.focal = as_float(dl_word(ti_byte_addr, at + 14));
			g_frame_cur.fog[0] = as_float(dl_word(ti_byte_addr, at + 25));
			g_frame_cur.fog[1] = as_float(dl_word(ti_byte_addr, at + 26));
			if (len >= 30) {
				for (r = 0; r < 3; r++)
					g_frame_cur.light[r] = as_float(dl_word(ti_byte_addr, at + 27 + r));
				g_frame_cur.have_light = 1;
			}
			rslog("    object    %u picks, %u longwords, viewport %u, "
			      "items from record %u, screen %dx%d\n",
			      dl_word(ti_byte_addr, at + 34), len,
			      dl_word(ti_byte_addr, at + 16),
			      dl_word(ti_byte_addr, at + 22),
			      (int)dl_word(ti_byte_addr, at + 19) + 1,
			      (int)dl_word(ti_byte_addr, at + 20) + 1);
			/* Twelve floats as four rows of three: a 3x3 rotation
			 * and a translation row. Written as the identity, which
			 * only reads as one at this shape. */
			for (r = 0; r < 4; r++) {
				rslog("      ");
				for (c = 0; c < 3; c++)
					rslog("%9.4f ", as_float(dl_word(ti_byte_addr, at + 2 + r * 3 + c)));
				rslog("\n");
			}
			rslog("      +0x54");
			for (r = 21; r < 34 && r < (int)len; r++) {
				uint32_t v = dl_word(ti_byte_addr, at + r);
				if ((v > 0x30000000u && v < 0x50000000u) || (v > 0xB0000000u && v < 0xD0000000u))
					rslog(" %.4f", as_float(v));
				else
					rslog(" %X", v);
			}
			rslog("\n");
			/* What follows the header is neither the item stream nor
			 * geometry: it is a list of **pick queries**, n of them
			 * at seven longwords each, capped at 32. The 68020 puts
			 * a screen X and Y in the first two; the renderer fills
			 * the rest in as it draws, with whatever it painted over
			 * that pixel.
			 *
			 * 0xFE019BE0 packs lw0 and lw1 into an XY address with
			 * MOVY and files it; 0xFE01A280 reads the frame buffer
			 * there while drawing and records the entity, the
			 * sub-part tag and its position; 0xFE019D50 copies the
			 * answers back out. lw2 == 0 means nothing was hit.
			 *
			 * The item stream lives in a type 7 record instead,
			 * named by +0x58. */
			g_pick_ti = ti_byte_addr;
			g_pick_at = at + 35;
			g_pick_n = dl_word(ti_byte_addr, at + 34);
			if (g_pick_n > 32) g_pick_n = 32;
			while (g_pick_n && g_pick_at + g_pick_n * 7 > at + len) g_pick_n--;
			for (r = 0; r < (int)dl_word(ti_byte_addr, at + 34) && r < 32; r++) {
				uint32_t q = at + 35 + r * 7;
				if (q + 6 >= at + len)
					break;
				rslog("        pick (%d,%d) -> entity %u part %u\n",
				      (int)dl_word(ti_byte_addr, q),
				      (int)dl_word(ti_byte_addr, q + 1),
				      dl_word(ti_byte_addr, q + 2),
				      dl_word(ti_byte_addr, q + 3));
			}
		} else if (type == 7) {
			/* The stream to its $000 - past the end the record states,
			 * to the end of the list if need be - and the record as long
			 * as the stream turned out to be. */
			uint32_t used;
			rslog("    items     %u longwords\n", len - 2);
			used = dl_items(ti_byte_addr, at + 2, count + 1 > at + 2 ? count + 1 - (at + 2) : 0);
			if (used > len - 2) len = used + 2;
		} else {
			uint32_t k;
			rslog("    type %u, %u longwords\n", type, len);
			/* A type 3 is an entity, a model id, a 3x3 and a
			 * position; the rest is its joints. A type 4 is laid
			 * out the same and then scaled - word 21, and word 23
			 * stretches it lengthwise - and is what lies on the
			 * ground: the gravel under a mesa (41), a dark marking
			 * (101), the shadow under each Mech (85, stretched 2). */
			/* In the display list's axes, as the camera is; the
			 * position's height comes negated, under the ground the
			 * Mech stands on otherwise. */
			/* Kind 4 is a lamp: the same record, its cone all round
			 * (both angles 180), lighting whatever is in range. Red
			 * Planet's tracks have them at the start and the ends. */
			if (type == 5 && len >= 18 && dl_word(ti_byte_addr, at + 4) == 1 &&
			    !g_frame_cur.have_sun) {
				float d[3], m;
				for (k = 0; k < 3; k++) d[k] = -as_float(dl_word(ti_byte_addr, at + 8 + k));
				m = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
				if (m > 0.5f && m < 2.0f && d[1] > 0.05f) {
					for (k = 0; k < 3; k++) g_frame_cur.sun[k] = d[k] / m;
					g_frame_cur.have_sun = 1;
				}
			}
			if (type == 5 && len >= 18 && (dl_word(ti_byte_addr, at + 4) == 3 ||
			    dl_word(ti_byte_addr, at + 4) == 4) &&
			    g_frame_cur.nspot < FRAME_SPOTS) {
				struct ras_spot *s = &g_frame_cur.spot[g_frame_cur.nspot++];
				for (k = 0; k < 3; k++)
					s->col[k] = as_float(dl_word(ti_byte_addr, at + 5 + k));
				s->dir[0] = as_float(dl_word(ti_byte_addr, at + 8));
				s->dir[1] = as_float(dl_word(ti_byte_addr, at + 9));
				s->dir[2] = as_float(dl_word(ti_byte_addr, at + 10));
				s->pos[0] = as_float(dl_word(ti_byte_addr, at + 11));
				s->pos[1] = fabsf(as_float(dl_word(ti_byte_addr, at + 12)));
				s->pos[2] = as_float(dl_word(ti_byte_addr, at + 13));
				s->r_out = as_float(dl_word(ti_byte_addr, at + 14));
				s->r_in = as_float(dl_word(ti_byte_addr, at + 15));
				s->cos_out = as_float(dl_word(ti_byte_addr, at + 16));
				s->cos_in = as_float(dl_word(ti_byte_addr, at + 17));
				if (dl_word(ti_byte_addr, at + 4) == 4) { s->cos_out = -2.0f; s->cos_in = -1.5f; }
				if (!(s->r_out > s->r_in && s->cos_in > s->cos_out)) g_frame_cur.nspot--;
			}
			if ((type == 3 || (type == 4 && len >= 24)) && len >= 18 &&
			    g_frame_cur.n < FRAME_OBJS) {
				int f = g_frame_cur.n++;
				g_frame_cur.obj[f].entity = dl_word(ti_byte_addr, at + 2);
				g_frame_cur.obj[f].model = dl_word(ti_byte_addr, at + 5);
				for (k = 0; k < MESH_VARMAX && MECH_VARS + k < len; k++)
					g_frame_cur.obj[f].var[k] = dl_word(ti_byte_addr, at + MECH_VARS + k);
				g_frame_cur.obj[f].nvar = k;
				g_frame_cur.obj[f].ground = type == 4;
				g_frame_cur.obj[f].scale = type == 4 ? as_float(dl_word(ti_byte_addr, at + 21)) : 1.0f;
				g_frame_cur.obj[f].stretch = type == 4 ? as_float(dl_word(ti_byte_addr, at + 23)) : 0.0f;
				g_frame_cur.obj[f].arms = type == 3 ? mech_arms(ti_byte_addr, at, len) : 0;
				g_frame_cur.obj[f].pose = -1;
				if (type == 3 && len >= MECH_POSE + MECH_SLOTS * 12 && g_frame_cur.npose < FRAME_POSES &&
				    g_frame_cur.obj[f].model >= 451 && g_frame_cur.obj[f].model <= 456) {
					int q = g_frame_cur.npose++, sl;
					for (sl = 0; sl < MECH_SLOTS; sl++)
						for (k = 0; k < 12; k++)
							g_frame_cur.pose[q][sl][k] = as_float(
								dl_word(ti_byte_addr, at + MECH_POSE + sl * 12 + k));
					g_frame_cur.obj[f].pose = q;
				} else if (type == 3 && len > MECH_VARS + 13 && g_frame_cur.npose < FRAME_POSES &&
					   dl_word(ti_byte_addr, at + MECH_VARS) < MESH_VARMAX) {
					/* Anything else with joints: word 33 counts its
					 * variables, the transforms follow them. Red
					 * Planet's doors have three (the leaves' slides are
					 * the first two), its racers sixteen. */
					uint32_t base = MECH_VARS + 1 + dl_word(ti_byte_addr, at + MECH_VARS);
					int sl, have = len > base ? (int)((len - base) / 12) : 0;
					if (have > 0) {
						int q = g_frame_cur.npose++;
						memset(g_frame_cur.pose[q], 0, sizeof g_frame_cur.pose[q]);
						for (sl = 0; sl < MECH_SLOTS; sl++) {
							float *p = g_frame_cur.pose[q][sl];
							p[0] = p[4] = p[8] = 1.0f;
							for (k = 0; sl < have && k < 12; k++)
								p[k] = as_float(dl_word(ti_byte_addr, at + base + sl * 12 + k));
						}
						g_frame_cur.obj[f].pose = q;
					}
				}
				if (g_mechdump_path && len > MECH_VARS + 46)
					mech_dump(ti_byte_addr, at, len);
				for (k = 0; k < 9; k++)
					g_frame_cur.obj[f].rot[k] = as_float(dl_word(ti_byte_addr, at + 6 + k));
				for (k = 0; k < 3; k++)
					g_frame_cur.obj[f].at[k] = as_float(dl_word(ti_byte_addr, at + 15 + k));
				if (g_frame_cur.have_cam && (!g_frame_at || g_frame_cur.seq <= g_frame_at))
					g_frame_keep = 1;
			}
			/* Types nobody has named yet are printed raw, eight to
			 * a line, floats where they look like floats - the Mech
			 * arrives as a type 3 and was invisible for as long as
			 * this branch printed only a length. */
			for (k = 2; k < len && k < 402 && at + k < count + 1; k++) {
				uint32_t v = dl_word(ti_byte_addr, at + k);
				if ((k - 2) % 8 == 0) rslog("      %4u ", k - 2);
				if ((v > 0x30000000u && v < 0x50000000u) ||
				    (v > 0xB0000000u && v < 0xD0000000u))
					rslog(" %10.4f", as_float(v));
				else
					rslog(" %10X", v);
				if ((k - 2) % 8 == 7) rslog("\n");
			}
			if ((k - 2) % 8) rslog("\n");
		}
		if (len == 0 || len > count + 1 - at) {
			rslog("    record length %u does not fit; stopping\n", len);
			pick_answer();
			return;
		}
		at += len;
	}
	pick_answer();
}

/* --frame-out: the last list that placed a model (or --frame-at's), drawn
 * and written as raw 480x360 RGB. */
static void frame_report(void)
{
	struct pod_frame *fr = g_frame_keep ? &g_frame_cur : &g_frame_last;	/* the run may stop mid-list */
	int poly, drawn;
	FILE *f;

	printf("\npod frame: ");
	if (!fr->have_cam || fr->n == 0) {
		printf("no frame placed a model\n");
		return;
	}
	poly = frame_draw(&g_sceneframe, fr, &drawn, 1);
	{
		/* (%d in the name is the pod's node: each pod of a battle its own) */
		static char path[512];
		snprintf(path, sizeof path, g_frameout, g_netnode);
		f = fopen(path, "wb");
	}
	if (f) {
		fwrite(g_sceneframe.px, 1, sizeof g_sceneframe.px, f);
		fclose(f);
		printf("  %s: %dx%d, %d models, %d polygons\n",
		       g_frameout, RAS_W, RAS_H, drawn, poly);
	}
}

/* --share-view: the live view's frames, for TeslaTech's spectator screen - the
 * pilot's view of BattleTech 3.0 and Red Planet, served by the pod's program.
 * Each drawn frame (at most 25 a second) is copied into a named shared
 * memory block, Local\battlepod-view-<node>: "BPVW", the width, the height
 * and a frame count (four u32, little-endian), then the picture, RGB, rows
 * top down. A reader takes a frame when the count has moved on. */
static int g_share_view;
#ifdef _WIN32
static uint8_t *g_share;
static void view_share(const uint8_t *px)
{
	static HANDLE map;
	static uint32_t n, last;
	uint32_t now = GetTickCount();
	if (!g_share_view || now - last < 40) return;
	last = now;
	if (!g_share) {
		char name[64];
		snprintf(name, sizeof name, "Local\\battlepod-view-%d", g_netnode);
		map = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 16 + RAS_W * RAS_H * 3, name);
		if (!map || !(g_share = MapViewOfFile(map, FILE_MAP_WRITE, 0, 0, 0))) { g_share_view = 0; return; }
		memcpy(g_share, "BPVW", 4);
		((uint32_t *)g_share)[1] = RAS_W;
		((uint32_t *)g_share)[2] = RAS_H;
	}
	memcpy(g_share + 16, px, RAS_W * RAS_H * 3);
	((volatile uint32_t *)g_share)[3] = ++n;
}
#else
static void view_share(const uint8_t *px) { (void)px; }
#endif

/* --record: the pod's own frames, drawn as --frame-out draws one, piped to
 * ffmpeg at 25 a second of the pod's clock (g_clock_val, in hundredths), so
 * the video keeps the game's time however fast or slow the emulator ran. No
 * window and no display, which is what makes it work over RDP and in CI. */
#define REC_EVERY 4			/* hundredths per video frame: 25 fps */
static const char *g_recpath;
static char g_recfile[512];		/* g_recpath with the node in it */
static FILE *g_rec;
static uint32_t g_rec_next;
static int g_rec_frames;

#ifdef _WIN32
#include <io.h>
#include <fcntl.h>
static HANDLE g_rec_proc;
#endif

static void rec_open(void)
{
	char cmd[1024], *path = g_recfile;
#ifdef _WIN32
	/* Not _popen: that goes through cmd.exe, which opens a console window
	 * when cockpit.exe (a GUI program) has none - on someone's screen. */
	SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
	STARTUPINFOA si = { sizeof si };
	PROCESS_INFORMATION pi;
	HANDLE rd, wr;

	snprintf(path, sizeof g_recfile, g_recpath, g_netnode);	/* a %d is the pod's node */
	snprintf(cmd, sizeof cmd, "ffmpeg -loglevel error -y -f rawvideo -pix_fmt rgb24 -s %dx%d "
		 "-r %d -i - -pix_fmt yuv420p \"%s\"", RAS_W, RAS_H, 100 / REC_EVERY, path);
	if (CreatePipe(&rd, &wr, &sa, 0)) {
		SetHandleInformation(wr, HANDLE_FLAG_INHERIT, 0);
		si.dwFlags = STARTF_USESTDHANDLES;
		si.hStdInput = rd;
		si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
		si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
		if (CreateProcessA(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW,
				   NULL, NULL, &si, &pi)) {
			CloseHandle(pi.hThread);
			g_rec_proc = pi.hProcess;
			g_rec = _fdopen(_open_osfhandle((intptr_t)wr, _O_BINARY), "wb");
		} else {
			CloseHandle(wr);
		}
		CloseHandle(rd);
	}
#else
	snprintf(path, sizeof g_recfile, g_recpath, g_netnode);	/* a %d is the pod's node */
	snprintf(cmd, sizeof cmd, "ffmpeg -loglevel error -y -f rawvideo -pix_fmt rgb24 -s %dx%d "
		 "-r %d -i - -pix_fmt yuv420p '%s'", RAS_W, RAS_H, 100 / REC_EVERY, path);
	g_rec = popen(cmd, "w");
#endif
	if (!g_rec) fprintf(stderr, "--record: could not start ffmpeg\n");
}

/* Called every few thousand instructions; writes every video frame the
 * clock has passed since the last call, the latest pod frame in each (black
 * until the first one). */
static void rec_poll(void)
{
	static struct raster r;
	static int drawn_seq = -1;
	int models;

	if (!g_rec_next) g_rec_next = g_clock_val;
	if (g_clock_val < g_rec_next) return;
	if (g_frame_latest.have_cam && g_frame_latest.seq != drawn_seq) {
		frame_draw(&r, &g_frame_latest, &models, 0);
		drawn_seq = g_frame_latest.seq;
	}
	while (g_clock_val >= g_rec_next) {
		fwrite(r.px, 1, sizeof r.px, g_rec);
		g_rec_frames++;
		g_rec_next += REC_EVERY;
	}
}

/* --snap ADDR:LEN:EVERY:FILE: LEN bytes at ADDR every EVERY hundredths of the
 * pod's clock, appended to FILE as the clock (4 bytes, big-endian) then the
 * bytes; %d in FILE is the pod's node. For finding what moves in a shared
 * block while a game runs. */
static int g_snap;
static uint32_t g_snap_base, g_snap_len, g_snap_every, g_snap_next;
static char g_snap_path[512];
static FILE *g_snap_f;

/* BATTLEPOD_PROFILE=FILE (%d the node): the pc every 4096 instructions,
 * counted, and the busiest written out as the run ends - where a pod spends
 * its time. */
#define PROF_N 65536
static uint32_t g_prof_pc[PROF_N], g_prof_n[PROF_N];
static int g_prof_on = -1;

static void prof_sample(uint32_t pc)
{
	uint32_t h = (pc * 2654435761u) >> 16;
	int k;
	for (k = 0; k < 64; k++, h = (h + 1) & (PROF_N - 1)) {
		if (g_prof_pc[h] == pc || !g_prof_n[h]) {
			g_prof_pc[h] = pc;
			g_prof_n[h]++;
			return;
		}
	}
}

static int prof_cmp(const void *a, const void *b)
{
	uint32_t x = g_prof_n[*(const int *)a], y = g_prof_n[*(const int *)b];
	return x < y ? 1 : x > y ? -1 : 0;
}

static void prof_report(void)
{
	static int idx[PROF_N];
	const char *path = getenv("BATTLEPOD_PROFILE");
	char p[512];
	uint64_t total = 0;
	FILE *f;
	int i, n = 0;
	if (!path) return;
	snprintf(p, sizeof p, path, g_netnode);
	if (!(f = fopen(p, "w"))) return;
	for (i = 0; i < PROF_N; i++)
		if (g_prof_n[i]) { idx[n++] = i; total += g_prof_n[i]; }
	qsort(idx, (size_t)n, sizeof *idx, prof_cmp);
	fprintf(f, "%llu samples\n", (unsigned long long)total);
	for (i = 0; i < n && i < 200; i++)
		fprintf(f, "%08X %8u %5.2f%%\n", g_prof_pc[idx[i]], g_prof_n[idx[i]], 100.0 * g_prof_n[idx[i]] / (double)total);
	fclose(f);
}

static void snap_poll(void)
{
	uint32_t k;

	if (g_clock_val < g_snap_next) return;
	g_snap_next = g_clock_val + g_snap_every;
	if (!g_snap_f) {
		char path[512];
		snprintf(path, sizeof path, g_snap_path, g_netnode);
		if (!(g_snap_f = fopen(path, "wb"))) { g_snap = 0; return; }
	}
	fputc((int)(g_clock_val >> 24), g_snap_f); fputc((int)(g_clock_val >> 16) & 255, g_snap_f);
	fputc((int)(g_clock_val >> 8) & 255, g_snap_f); fputc((int)g_clock_val & 255, g_snap_f);
	for (k = 0; k < g_snap_len; k++) fputc((int)m68k_read_memory_8(g_snap_base + k), g_snap_f);
	fflush(g_snap_f);
}

static void rec_close(void)
{
#ifdef _WIN32
	fclose(g_rec);
	WaitForSingleObject(g_rec_proc, INFINITE);
	CloseHandle(g_rec_proc);
#else
	pclose(g_rec);
#endif
	printf("\nrecorded %d frames (%.1f s of pod time) to %s\n",
	       g_rec_frames, g_rec_frames * REC_EVERY / 100.0, g_recfile);
}

/* The request is staged in 68k RAM, memcpy'd into the queue at block+8, and the
 * same bytes are copied back out as the reply once the command completes. So:
 * read the request here, answer in place, then clear the status word. */
static void rstub_post(void)
{
	uint32_t w[24];
	int n = 0, i;

	g_rscmd++;
	while (n < (int)(sizeof w / sizeof w[0])) {
		w[n] = rs_get(8 + n * 4);
		if (w[n++] == 0xFFFFFFFFu) break;
	}

	if (g_rscmd <= 400) {
		rslog("cmd %-4d op=%08X  ", g_rscmd, w[0]);
		for (i = 1; i < n; i++) rslog("%08X ", w[i]);
	}

	/* Reply fields sit at +8/+0xC/+0x10 of the request: error, handle, addr
	 * (that order, read straight off the ROM's own unpacking of the reply). */
	if (w[0] == RS_OP_ALLOC && n >= 3) {
		uint32_t size = (w[1] + 15) & ~15u;
		uint32_t addr = g_rsheap;
		if (g_rsheap + size <= RSTUB_HEAP_68K - TI_TO_68K + RSTUB_HEAP_LEN) {
			g_rsheap += size;
			rs_put(8 + 2 * 4, 0);			/* error  */
			rs_put(8 + 3 * 4, ++g_rshandle);	/* handle */
			rs_put(8 + 4 * 4, addr);		/* addr   */
			if (g_rscmd <= 400)
				rslog(" -> handle %u addr %08X", g_rshandle, addr);
		} else if (g_rscmd <= 400) {
			rslog(" -> OUT OF HEAP");
		}
	}
	if (g_rscmd <= 400) rslog("\n");
	/* Past the logged window the list is still walked when a frame is
	 * wanted, silently, so --frame-out sees the latest one rather than
	 * the four-hundredth - and always while its pick queries are being
	 * answered (pick_answer): a pod that draws nothing, the CPU pilots',
	 * would otherwise never have a target after its drop. */
	if (w[0] == RS_OP_RENDER && n >= 2 && (g_rscmd <= 400 || g_frameout || g_capture || pick_on())) {
		g_rsquiet = g_rscmd > 400;
		rstub_dlist(w[1]);
		g_rsquiet = 0;
	}

	rs_put(4, 0);			/* command complete */
	m68k_write_memory_32(RSTUB_FLAG, RSTUB_MAGIC);	/* renderer ready again */

	/* A real board would take a while and then interrupt. This one takes no
	 * time at all, which is the fastest a board could be and is the same
	 * simplification the audio stub makes. */
	if (g_rirq && w[0] == RS_OP_RENDER) {
		/* The handler reads a *word* at the CSR, so the cause has to be in
		 * the high half of the longword there. */
		g_rirq_pending = g_rirq_delay > 0 ? g_rirq_delay : 1;
	}
}

/* The line stays up until the handler acknowledges by clearing bit 7. */
static int rirq_asserted(void)
{
	uint8_t *p;
	if (g_rirq_pending > 1) return 0;		/* still working */
	/* In real time a frame takes at least 3 hundredths, about the 30 a
	 * second the board managed. Without this an instant renderer lets a pod
	 * post frames - and its position broadcasts with them - thousands of
	 * times a second, and a network of pods drowns in them. */
	if (g_rirq_pending == 1 && g_clock_rt && g_clock_val < g_rirq_next)
		return 0;
	if (g_rirq_pending == 1) {			/* just finished */
		g_rirq_next = g_clock_val + (uint32_t)g_frame_gap;
		m68k_write_memory_32(RIRQ_CSR, (uint32_t)RIRQ_DONE << 16);
		g_rirq_pending = -1;
	}
	if (g_rirq_pending != -1) return 0;
	p = g_page[RIRQ_CSR >> PAGE_BITS];
	if (!p) return 0;
	if (p[(RIRQ_CSR + 1) & (PAGE_SIZE - 1)] & 0x80) return 1;
	g_rirq_pending = 0;				/* acknowledged */
	return 0;
}

static void rstub_write(uint32_t off, uint32_t v)
{
	if (off == 4 && v) rstub_post();
}

static void poke32(uint32_t a, uint32_t v)
{
	uint8_t *p = g_page[a >> PAGE_BITS];
	uint32_t o = a & (PAGE_SIZE - 1);
	if (!p) return;
	p[o] = (uint8_t)(v >> 24); p[o+1] = (uint8_t)(v >> 16);
	p[o+2] = (uint8_t)(v >> 8); p[o+3] = (uint8_t)v;
}

/* The firmware clears the ready word and waits for the renderer to write pi
 * back; it also uploads R.BIN straight over this part of the renderer's memory,
 * which on real hardware the TI then rewrites for itself once it is running.
 * Restoring both words here models a renderer that is always instantly ready. */
static void rstub_flag_write(uint32_t v)
{
	if (v == RSTUB_MAGIC) return;
	poke32(RSTUB_FLAG, RSTUB_MAGIC);
	poke32(RSTUB_PTR, g_rstub - TI_TO_68K);
}

static int rstub_read(uint32_t a, unsigned *out)
{
	if (!g_rstub) return 0;
	if (a == RSTUB_PTR)  { *out = g_rstub - TI_TO_68K; return 1; }
	if (a == RSTUB_FLAG) { *out = RSTUB_MAGIC; return 1; }
	return 0;
}

/* --------------------------------------------------------- m68k callbacks */

unsigned int m68k_read_memory_8(unsigned int a)
{
	uint8_t *p = g_page[a >> PAGE_BITS];
	unsigned t;
	if (g_watch_len && (a - g_watch_base) < g_watch_len) note(a, 1, 0, 0);
	if (p) return p[a & (PAGE_SIZE - 1)];
	note(a, 1, 0, 0);
	if (duart_read(a, &t)) return t;
	return g_openbus & 0xFF;
}

unsigned int m68k_read_memory_16(unsigned int a)
{
	uint8_t *p = g_page[a >> PAGE_BITS];
	uint32_t o = a & (PAGE_SIZE - 1);
	unsigned t;
	if (g_watch_len && (a - g_watch_base) < g_watch_len) note(a, 2, 0, 0);
	if (p && o <= PAGE_SIZE - 2) return ((unsigned)p[o] << 8) | p[o + 1];
	if (!p && o <= PAGE_SIZE - 2) { note(a, 2, 0, 0); return poke_take(a, &t) ? (t & 0xFFFF) : (g_openbus & 0xFFFF); }
	return (m68k_read_memory_8(a) << 8) | m68k_read_memory_8(a + 1);
}

unsigned int m68k_read_memory_32(unsigned int a)
{
	uint8_t *p = g_page[a >> PAGE_BITS];
	uint32_t o = a & (PAGE_SIZE - 1);
	unsigned t;
	if ((a - g_vbr) < 0x400 && !(a & 3)) g_vecfetch = a;
	if (g_watch_len && (a - g_watch_base) < g_watch_len) note(a, 4, 0, 0);
	if (p && o <= PAGE_SIZE - 4)
		return ((unsigned)p[o] << 24) | ((unsigned)p[o+1] << 16) |
		       ((unsigned)p[o+2] << 8) | p[o+3];
	if (!p && o <= PAGE_SIZE - 4) {
		note(a, 4, 0, 0);
		if (rstub_read(a, &t)) return t;
		if (poke_take(a, &t)) return t;
		return tick_take(a, &t) ? t : g_openbus;
	}
	return (m68k_read_memory_16(a) << 16) | m68k_read_memory_16(a + 2);
}

static void wtrap(uint32_t a, int size, uint32_t v)
{
	if (!g_wtrap_len || (a - g_wtrap_base) >= g_wtrap_len) return;
	if (g_wtrap_n++ >= WTRAP_MAX) return;
	printf("wtrap %08X size %d = %08X  from pc %08X\n",
	       a, size, v, m68k_get_reg(NULL, M68K_REG_PPC));
}

void m68k_write_memory_8(unsigned int a, unsigned int v)
{
	uint8_t *p = g_page[a >> PAGE_BITS];
	if (g_wtrap_len) wtrap(a, 1, v & 0xFF);
	if (p) { p[a & (PAGE_SIZE - 1)] = (uint8_t)v; return; }
	duart_write(a, v);
	note(a, 1, 1, v & 0xFF);
}

void m68k_write_memory_16(unsigned int a, unsigned int v)
{
	uint8_t *p = g_page[a >> PAGE_BITS];
	uint32_t o = a & (PAGE_SIZE - 1);
	if (g_wtrap_len) wtrap(a, 2, v & 0xFFFF);
	if (p && o <= PAGE_SIZE - 2) { p[o] = (uint8_t)(v >> 8); p[o+1] = (uint8_t)v; return; }
	if (!p && o <= PAGE_SIZE - 2) { note(a, 2, 1, v & 0xFFFF); return; }
	m68k_write_memory_8(a, v >> 8);
	m68k_write_memory_8(a + 1, v);
}

void m68k_write_memory_32(unsigned int a, unsigned int v)
{
	uint8_t *p = g_page[a >> PAGE_BITS];
	uint32_t o = a & (PAGE_SIZE - 1);
	if (g_wtrap_len) wtrap(a, 4, v);
	if (p && o <= PAGE_SIZE - 4) {
		p[o] = (uint8_t)(v >> 24); p[o+1] = (uint8_t)(v >> 16);
		p[o+2] = (uint8_t)(v >> 8); p[o+3] = (uint8_t)v;
		if (g_rstub) {
			if (a >= g_rstub && a < g_rstub + RSTUB_WINDOW)
				rstub_write(a - g_rstub, v);
			else if (a == RSTUB_FLAG)
				rstub_flag_write(v);
		}
		if (g_astub && a == g_astub + 4) {
			astub_push(m68k_read_memory_32(g_astub + 0xC + (((v - 4) >> 2) & 0x1F) * 4));
			poke32(g_astub + 8, v);		/* drained already */
			poke32(g_astub, ASTUB_SIG | 1);	/* and downloaded */
		}
		return;
	}
	if (!p && o <= PAGE_SIZE - 4) { note(a, 4, 1, v); return; }
	m68k_write_memory_16(a, v >> 16);
	m68k_write_memory_16(a + 2, v);
}

/* The disassembler must not pollute the bus log - it is our reads, not the ROM's. */
static unsigned int peek(uint32_t a, int n)
{
	unsigned int v = 0;
	uint8_t *p;
	while (n--) {
		p = g_page[a >> PAGE_BITS];
		v = (v << 8) | (p ? p[a & (PAGE_SIZE - 1)] : (g_openbus & 0xFF));
		a++;
	}
	return v;
}

unsigned int m68k_read_disassembler_8 (unsigned int a) { return peek(a, 1); }
unsigned int m68k_read_disassembler_16(unsigned int a) { return peek(a, 2); }
unsigned int m68k_read_disassembler_32(unsigned int a) { return peek(a, 4); }

/* ------------------------------------------------------------- load script */

/* Each image carries a 28-byte header: 0x601A (a BRA.S to the entry stub at
 * +0x1C), then text/data/bss sizes. text+data always equals filesize-28 in the
 * 13.1.8 release, which is how the field layout below was confirmed. */
typedef struct {
	char     name[64];
	char     path[1024];
	uint32_t addr;
	long     size;
	int      has_hdr;
	uint32_t text, data, bss;
} Image;

#define MAXIMG 32
static Image   g_img[MAXIMG];
static int     g_nimg;
static uint32_t g_entry;
static int     g_have_entry;

static void dirname_of(const char *path, char *out, size_t n)
{
	const char *s = path, *cut = NULL;
	for (; *s; s++) if (*s == '/' || *s == '\\') cut = s;
	if (!cut) { snprintf(out, n, "."); return; }
	snprintf(out, n, "%.*s", (int)(cut - path), path);
}

static int ieq(const char *a, const char *b)
{
	for (; *a && *b; a++, b++) if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
	return *a == *b;
}

/* VWE scripts name files in whatever case the author felt like that day. */
static int find_in(const char *dir, const char *name, char *out, size_t n)
{
	DIR *d = opendir(dir);
	struct dirent *e;
	if (!d) return 0;
	while ((e = readdir(d))) {
		if (ieq(e->d_name, name)) {
			snprintf(out, n, "%s/%s", dir, e->d_name);
			closedir(d);
			return 1;
		}
	}
	closedir(d);
	return 0;
}

/* The Load scripts sit in "Game Files" but name images that live one level
 * down in "Cockpit Software", so search the script's directory and its
 * immediate subdirectories. */
static int find_file(const char *dir, const char *name, char *out, size_t n)
{
	DIR *d;
	struct dirent *e;

	if (find_in(dir, name, out, n)) return 1;

	d = opendir(dir);
	if (!d) return 0;
	while ((e = readdir(d))) {
		char sub[1024];
		if (e->d_name[0] == '.') continue;
		snprintf(sub, sizeof sub, "%s/%s", dir, e->d_name);
		if (find_in(sub, name, out, n)) { closedir(d); return 1; }
	}
	closedir(d);
	return 0;
}

static uint32_t rd32(const uint8_t *p) {
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* ------------------------------------------------- the secondary display */

/* The pod's second screen is an Amiga board, and its program is a plain 601A
 * image: text 56,704, data 4,720, bss 692. Its header says `ABSFLAG = 1` -
 * **no relocations** - and its first instruction is `jmp $0000E112`, an
 * absolute address inside its own data. So it is linked to run at zero, which
 * is what a bare-metal display board with no operating system looks like.
 *
 * The load script puts it at 0x400003E4 for the 68020 to copy across. To run
 * it we put it where it expects to be instead: text and data at 0, bss zeroed
 * behind them, and start at 0. */
static const char *g_amiga;

static int amiga_load(const char *path)
{
	uint8_t hdr[28];
	uint32_t text, data, bss, a;
	long n;
	FILE *f = fopen(path, "rb");

	if (!f) { fprintf(stderr, "cannot open %s\n", path); return 0; }
	if (fread(hdr, 1, 28, f) != 28 || hdr[0] != 0x60 || hdr[1] != 0x1A) {
		fprintf(stderr, "%s is not a 601A image\n", path);
		fclose(f);
		return 0;
	}
	text = rd32(hdr + 2);
	data = rd32(hdr + 6);
	bss  = rd32(hdr + 10);
	n = (long)text + data;

	ram_add(0, (uint32_t)n + bss + 0x100);
	for (a = 0; a < (uint32_t)n; a++) {
		int c = fgetc(f);
		if (c == EOF) break;
		g_page[a >> PAGE_BITS][a & (PAGE_SIZE - 1)] = (uint8_t)c;
	}
	fclose(f);

	printf("secondary display %s: text %u, data %u, bss %u, linked at 0\n",
	       path, text, data, bss);
	printf("  absflag %u (%s)\n", (unsigned)((hdr[26] << 8) | hdr[27]),
	       ((hdr[26] << 8) | hdr[27]) ? "no relocations" : "relocatable");
	return 1;
}

static int load_script(const char *script)
{
	char dir[1024], *buf, *p;
	long len;
	FILE *f = fopen(script, "rb");

	if (!f) { fprintf(stderr, "cannot open load script: %s\n", script); return 0; }
	fseek(f, 0, SEEK_END); len = ftell(f); fseek(f, 0, SEEK_SET);
	buf = malloc(len + 1);
	if (fread(buf, 1, len, f) != (size_t)len) { fclose(f); free(buf); return 0; }
	buf[len] = 0;
	fclose(f);

	dirname_of(script, dir, sizeof dir);

	/* Classic Mac text: CR line endings. Normalise both, then walk lines. */
	for (p = buf; *p; p++) if (*p == '\r') *p = '\n';

	for (p = strtok(buf, "\n"); p; p = strtok(NULL, "\n")) {
		char name[64];
		uint32_t addr;
		char *q, *e;
		size_t nl;

		while (*p == ' ' || *p == '\t') p++;
		if (*p != '"') continue;
		q = strchr(p + 1, '"');
		if (!q) continue;
		nl = (size_t)(q - (p + 1));
		if (nl >= sizeof name) nl = sizeof name - 1;
		memcpy(name, p + 1, nl);
		name[nl] = 0;

		addr = (uint32_t)strtoul(q + 1, &e, 16);
		if (e == q + 1) continue;

		if (ieq(name, "Go_Address")) { g_entry = addr; g_have_entry = 1; continue; }
		if (g_nimg >= MAXIMG) { fprintf(stderr, "too many images\n"); break; }

		{
			Image *im = &g_img[g_nimg];
			snprintf(im->name, sizeof im->name, "%s", name);
			im->addr = addr;
			if (!find_file(dir, name, im->path, sizeof im->path) &&
			    !find_file(dir, name, im->path, sizeof im->path)) {
				fprintf(stderr, "MISSING image file: %s (looked in %s)\n", name, dir);
				free(buf);
				return 0;
			}
			g_nimg++;
		}
	}
	free(buf);
	return 1;
}

static int load_images(void)
{
	int i;
	printf("images\n");
	printf("  %-24s %10s  %-8s  %-8s %-8s %-8s  %s\n",
	       "name", "bytes", "load", "text", "data", "bss", "bss ends");
	for (i = 0; i < g_nimg; i++) {
		Image *im = &g_img[i];
		FILE *f = fopen(im->path, "rb");
		uint8_t *d;
		long n;
		uint32_t a;

		if (!f) { fprintf(stderr, "cannot open %s\n", im->path); return 0; }
		fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
		d = malloc(n);
		if (fread(d, 1, n, f) != (size_t)n) { fclose(f); free(d); return 0; }
		fclose(f);
		im->size = n;

		if (n >= 28 && d[0] == 0x60 && d[1] == 0x1A) {
			im->has_hdr = 1;
			im->text = rd32(d + 2);
			im->data = rd32(d + 6);
			im->bss  = rd32(d + 10);
		}

		ram_add(im->addr, (uint32_t)n);
		for (a = 0; a < (uint32_t)n; a++)
			g_page[(im->addr + a) >> PAGE_BITS][(im->addr + a) & (PAGE_SIZE - 1)] = d[a];
		free(d);

		printf("  %-24s %10ld  %08X", im->name, n, im->addr);
		if (im->has_hdr) {
			uint32_t bss_end = im->addr + 28 + im->text + im->data + im->bss;
			printf("  %08X %08X %08X  %08X%s\n",
			       im->text, im->data, im->bss, bss_end,
			       (im->text + im->data + 28 == (uint32_t)n) ? "" : "  <- text+data != size");
			/* bss is left as-is: fresh pages are already zero. */
			ram_add(im->addr, 28 + im->text + im->data + im->bss);
		} else {
			printf("  %-8s %-8s %-8s  %-8s  (raw, no 601A header)\n", "-", "-", "-", "-");
		}
	}
	return 1;
}

/* --------------------------------------------------------------- reporting */

static int hit_cmp(const void *a, const void *b)
{
	const Hit *x = a, *y = b;
	uint32_t xt = x->reads + x->writes, yt = y->reads + y->writes;
	if (xt != yt) return xt < yt ? 1 : -1;
	return x->addr < y->addr ? -1 : 1;
}

static void sizes_str(uint8_t s, char *out)
{
	int n = 0;
	if (s & 1) out[n++] = 'b';
	if (s & 2) out[n++] = 'w';
	if (s & 4) out[n++] = 'l';
	out[n] = 0;
}

static void report(int top, const char *csv)
{
	Hit *v = malloc(sizeof(Hit) * (g_nhit ? g_nhit : 1));
	uint32_t i, n = 0;
	uint32_t region = 0xFFFFFFFFu, rcount = 0, rlow = 0, rhigh = 0;

	for (i = 0; i < HITCAP; i++) if (g_hit[i].used) v[n++] = g_hit[i];
	qsort(v, n, sizeof(Hit), hit_cmp);

	printf("\nunmapped bus accesses: %u reads, %u writes, %u distinct addresses%s\n",
	       g_reads_total, g_writes_total, n,
	       g_hit_dropped ? " (table full, some dropped)" : "");

	if (!n) { free(v); return; }

	/* Region summary: 64 KB granularity, sorted by address. */
	{
		Hit *byaddr = malloc(sizeof(Hit) * n);
		memcpy(byaddr, v, sizeof(Hit) * n);
		for (i = 0; i + 1 < n; i++) {	/* insertion sort by address */
			uint32_t j = i + 1;
			while (j > 0 && byaddr[j - 1].addr > byaddr[j].addr) {
				Hit t = byaddr[j - 1]; byaddr[j - 1] = byaddr[j]; byaddr[j] = t; j--;
			}
		}
		printf("\nregions touched (64K granularity)\n");
		for (i = 0; i < n; i++) {
			uint32_t r = byaddr[i].addr >> 16;
			if (r != region) {
				if (region != 0xFFFFFFFFu)
					printf("  %08X-%08X  %6u access  %08X..%08X\n",
					       region << 16, (region << 16) + 0xFFFF, rcount, rlow, rhigh);
				region = r; rcount = 0; rlow = byaddr[i].addr; rhigh = byaddr[i].addr;
			}
			rcount += byaddr[i].reads + byaddr[i].writes;
			if (byaddr[i].addr > rhigh) rhigh = byaddr[i].addr;
		}
		printf("  %08X-%08X  %6u access  %08X..%08X\n",
		       region << 16, (region << 16) + 0xFFFF, rcount, rlow, rhigh);
		free(byaddr);
	}

	printf("\ntop %u addresses by traffic\n", n < (uint32_t)top ? n : (uint32_t)top);
	printf("  %-10s %-5s %8s %8s  %-10s %s\n", "address", "size", "reads", "writes", "first pc", "last write");
	for (i = 0; i < n && i < (uint32_t)top; i++) {
		char sz[8];
		sizes_str(v[i].sizes, sz);
		printf("  %08X   %-5s %8u %8u  %08X", v[i].addr, sz, v[i].reads, v[i].writes, v[i].first_pc);
		if (v[i].wrote) printf("   %08X\n", v[i].last_write); else printf("\n");
	}

	if (csv) {
		FILE *f = fopen(csv, "w");
		if (!f) perror(csv);
		if (f) {
			fprintf(f, "address,sizes,reads,writes,first_pc,last_write\n");
			for (i = 0; i < n; i++) {
				char sz[8];
				sizes_str(v[i].sizes, sz);
				fprintf(f, "%08X,%s,%u,%u,%08X,%08X\n",
				        v[i].addr, sz, v[i].reads, v[i].writes, v[i].first_pc, v[i].last_write);
			}
			fclose(f);
			printf("\nwrote %s (%u rows)\n", csv, n);
		}
	}
	free(v);
}

/* An unmapped read from the vector table is the CPU taking an exception with
 * no vectors installed - far more informative than "pc went nowhere". */
static const char *vector_name(uint32_t addr)
{
	static const char *v[] = {
		"reset ssp", "reset pc", "bus error", "address error",
		"illegal instruction", "divide by zero", "chk", "trapv",
		"privilege violation", "trace", "line 1010 (A-line)",
		"line 1111 (F-line / FPU or coprocessor)", "-", "coprocessor protocol",
		"format error", "uninitialised interrupt"
	};
	uint32_t n;
	if (addr >= 0x400 || (addr & 3)) return NULL;
	n = addr >> 2;
	if (n < sizeof v / sizeof v[0]) return v[n];
	if (n >= 24 && n <= 31) return "autovector interrupt";
	if (n >= 32 && n <= 47) return "trap #n";
	if (n >= 48 && n <= 54) return "fpu exception";
	return "vector";
}

static void disasm_at(uint32_t pc, int count)
{
	int i;
	for (i = 0; i < count; i++) {
		char buf[128];
		unsigned n;
		if (!mapped(pc)) { printf("  %08X  <unmapped>\n", pc); return; }
		n = m68k_disassemble(buf, pc, g_dis_cpu);
		printf("  %08X  %s\n", pc, buf);
		pc += n;
	}
}

/* --------------------------------------------------------------- self test */

/* Smallest thing that fails if the harness breaks: a hand-assembled program
 * that pokes a known unmapped address, then halts on an unmapped PC. */
/* A synthetic display list, in the shape the ROM's emitters build: a leading
 * longword count, then a viewport record and an object record. Nothing in the
 * release exercises the decoder yet - a cockpit that has not started a game
 * never sends a render command - so this is what keeps it honest. */
static const uint32_t g_dl_test[] = {
	12 + 49 + 14,				/* longwords that follow        */
	8, 10, 0, 0, 479, 359, 480, 360, 239, 179, 0, 0,
	1, 47,					/* length is what follows these */
	0x3F800000, 0, 0,			/* +0x08: the matrix, identity  */
	0, 0x3F800000, 0,
	0, 0, 0x3F800000,
	0, 0, 0,				/* its translation row          */
	0, 0x3F800000,				/* +0x38, +0x3C                 */
	2,					/* +0x40: the viewport to use   */
	0, 0,
	479, 359,				/* +0x4C, +0x50: screen extent  */
	0,
	3,					/* +0x58: which type 7 record   */
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	2,					/* +0x88: how many pick queries */
	120, 200, 0, 0, 0, 0, 0,		/* each seven longwords, the    */
	300, 90, 0, 0, 0, 0, 0,			/* first two a screen X and Y   */
	7, 12,					/* a type 7 record: the items   */
	0x040, 0, 0, 0, 0, 0, 0, 0,		/* an eight-longword item       */
	0x1E0, 0x4C4C4548, 0x0000004F,		/* "HELLO", bytes reversed      */
	0x000					/* end of the item stream       */
};

static uint32_t dl_test_read(uint32_t a)
{
	uint32_t i = (a - TI_TO_68K) / 4;
	return i < sizeof g_dl_test / sizeof g_dl_test[0] ? g_dl_test[i] : 0;
}

static int selftest_dlist(void)
{
	size_t mark = g_rsloglen;
	g_dl_read = dl_test_read;
	rstub_dlist(0);
	g_dl_read = m68k_read_memory_32;
	if (!strstr(g_rslog + mark, "viewport  (0,0)-(479,359)  480x360  centre (239,179)")) {
		printf("FAIL: viewport record not decoded\n%s", g_rslog + mark);
		return 1;
	}
	if (!strstr(g_rslog + mark,
		    "object    2 picks, 49 longwords, viewport 2, "
		    "items from record 3, screen 480x360") ||
	    !strstr(g_rslog + mark, "pick (120,200) -> entity 0 part 0") ||
	    !strstr(g_rslog + mark, "pick (300,90) -> entity 0 part 0")) {
		printf("FAIL: object record not decoded\n%s", g_rslog + mark);
		return 1;
	}
	/* Items now print their payload rather than their length, because the
	 * lengths were known and the meanings were not. */
	if (!strstr(g_rslog + mark, "item $040  0  0  0  0  0  0  0") ||
	    !strstr(g_rslog + mark, "item $1E0 \"HELLO\"") ||
	    !strstr(g_rslog + mark, "item $000\n")) {
		printf("FAIL: item stream not decoded\n%s", g_rslog + mark);
		return 1;
	}
	if (!strstr(g_rslog + mark, "   1.0000    0.0000    0.0000 \n"
				    "         0.0000    1.0000    0.0000 \n"
				    "         0.0000    0.0000    1.0000 \n"
				    "         0.0000    0.0000    0.0000 \n")) {
		printf("FAIL: object matrix not decoded\n%s", g_rslog + mark);
		return 1;
	}
	g_rsloglen = mark;
	g_rslog[mark] = 0;
	return 0;
}

static int selftest(void)
{
	if (selftest_dlist()) return 1;

	static const uint8_t prog[] = {
		0x23, 0xFC, 0xDE, 0xAD, 0xBE, 0xEF, 0x00, 0xFF, 0x00, 0x00,
							/* move.l #$DEADBEEF,$00FF0000 */
		0x4E, 0xF9, 0x7F, 0x00, 0x00, 0x00	/* jmp     $7F000000           */
	};
	uint32_t i, pc;

	ram_add(0x1000, 0x1000);
	for (i = 0; i < sizeof prog; i++)
		g_page[(0x1000 + i) >> PAGE_BITS][(0x1000 + i) & (PAGE_SIZE - 1)] = prog[i];

	m68k_init();
	m68k_set_cpu_type(M68K_CPU_TYPE_68020);
	m68k_pulse_reset();
	m68k_execute(1);		/* drains RESET_CYCLES; executes nothing */
	m68k_set_reg(M68K_REG_PC, 0x1000);
	m68k_set_reg(M68K_REG_SP, 0x2000);
	m68k_execute(1);
	m68k_execute(1);
	pc = m68k_get_reg(NULL, M68K_REG_PC);

	if (g_writes_total != 1)  { printf("FAIL: expected 1 unmapped write, got %u\n", g_writes_total); return 1; }
	if (g_hit[0].used == 0 && g_nhit != 1) { printf("FAIL: hit table empty\n"); return 1; }
	if (pc != 0x7F000000)     { printf("FAIL: pc = %08X, expected 7F000000\n", pc); return 1; }
	for (i = 0; i < HITCAP; i++)
		if (g_hit[i].used && g_hit[i].addr == 0x00FF0000 && g_hit[i].last_write == 0xDEADBEEF) {
			printf("selftest OK (cpu runs, unmapped writes logged, pc tracked)\n");
			return 0;
		}
	printf("FAIL: write to 00004000 not logged correctly\n");
	return 1;
}

/* -------------------------------------------------------------------- main */

static void usage(void)
{
	printf(
	"battlepod - VWE cockpit bring-up harness (phase 0)\n"
	"\n"
	"usage: battlepod <Load_script> [options]\n"
	"       battlepod --selftest\n"
	"\n"
	"memory\n"
	"  --ram BASE:LEN   declare a RAM region (hex, repeatable)\n"
	"                   default: 02000000:1000000 and 40000000:100000\n"
	"  --openbus HEX    value returned by unmapped reads (default FFFFFFFF)\n"
	"\n"
	"devices\n"
	"  --duart BASE     model the MC68681 DUART at BASE. Channel B is the\n"
	"                   console: its output is captured and its receiver fed\n"
	"  --duart-in TEXT  feed TEXT to the console receiver (\\r and \\n work)\n"
	"  --astub [ADDR]   stand in for the audio board (default 50001000):\n"
	"                   answer the signature and drain its download ring\n"
	"                   as fast as the 68020 fills it\n"
	"  --rio-baud N     the Remote I/O line's speed, which paces channel A's\n"
	"                   transmitter (default 9600; 0: every byte at once)\n"
	"  --rio-port H:P   the Remote I/O link on UDP for a cockpit bridge: 'r'\n"
	"                   datagrams out, 'R' in (docs/api.md)\n"
	"  --rio-dump FILE  every byte the pod sends the panel, as sent\n"
	"  --rirq [LEVEL]   let the renderer finish a frame: raise its vector 0x42\n"
	"                   interrupt after every render (default level 5)\n"
	"  --rstub ADDR     stand in for the TMS340 renderer: comm block at ADDR,\n"
	"                   acknowledge every command, log the queue, serve allocations\n"
	"  --poke ADDR=HEX  unmapped reads at ADDR return HEX\n"
	"  --set ADDR=HEX   write a longword into memory after loading, for answers\n"
	"                   a device would have left there - or to patch the firmware\n"
	"  --tick ADDR      unmapped long reads at ADDR return a rising counter,\n"
	"                   which walks past a poll-until-it-changes handshake\n"
	"\n"
	"running\n"
	"  --entry ADDR     override Go_Address\n"
	"  --sp ADDR        initial supervisor stack pointer (default 02FFFF00)\n"
	"  --steps N        instruction budget (default 200000000)\n"
	"  --cpu TYPE       68020 | 68030 | 68040 (default 68040, the only\n"
	"                   Musashi profile with the FPU enabled)\n"
	"  --headless       open no windows (cockpit): over RDP, in CI\n"
	"  --record FILE    the pod's own frames as video, 25 a second of its\n"
	"                   clock, through ffmpeg (on PATH); %%d is the pod's node\n"
	"  --mech-dump FILE every Mech record of every display list, a line each\n"
	"  --snap A:N:T:F   N bytes at hex A every T hundredths of the pod's clock,\n"
	"                   appended to F (the clock, then the bytes; %%d the node)\n"
	"\n"
	"reading the firmware\n"
	"  --trace N        disassemble the first N instructions\n"
	"  --trace-from N   start tracing at instruction N\n"
	"  --dis ADDR[:N]   disassemble N instructions at ADDR and exit\n"
	"  --top N          addresses to list in the report (default 40)\n"
	"  --csv FILE       write the full unmapped-access table\n"
	"\n"
	"Point it at a Load script from an extracted VWE release, e.g.\n"
	"  battlepod \"...../Console Files/Game Files/Full_Load_3_0\"\n");
}

int main(int argc, char **argv)
{
	const char *script = NULL, *csv = NULL;
	uint32_t set_addr[16], set_val[16];
	int nset = 0;
	unsigned cpu = M68K_CPU_TYPE_68040;
	uint32_t dis_at = 0;
	int dis_n = 32;
	const char *cpu_name = "68040";
	uint32_t sp = 0x02FFFF00, ramspec = 0;
	/* The firmware installs vector 71 at 0x0200011C, so its monitor left VBR
	 * at the CPU board's RAM base. Nothing in the release sets it itself. */
	uint32_t vbr = 0x02000000, sr = 0x2000, monitor_base = 0;
	int irq_level = 4;
	uint64_t budget = 200000000, trace_n = 0, trace_from = 0;
	int top = 40, i;
	uint64_t step;
	uint32_t pc = 0, blk_lo = 0xFFFFFFFFu, blk_hi = 0;
	uint32_t blk_regs[16] = {0};
	int blk_have = 0;

	/* A crash loses whatever stdout had buffered; this keeps it. */
	if (getenv("BATTLEPOD_UNBUFFERED")) setvbuf(stdout, NULL, _IONBF, 0);
	const char *stop = "instruction budget exhausted";

	for (i = 1; i < argc; i++) {
		const char *a = argv[i];
		if (!strcmp(a, "--selftest")) return selftest();
		else if (!strcmp(a, "-h") || !strcmp(a, "--help")) { usage(); return 0; }
		else if (!strcmp(a, "--ram") && i + 1 < argc) {
			char *c;
			uint32_t base = (uint32_t)strtoul(argv[++i], &c, 16);
			uint32_t len  = (*c == ':') ? (uint32_t)strtoul(c + 1, NULL, 16) : 0;
			if (!len) { fprintf(stderr, "--ram wants BASE:LEN in hex\n"); return 1; }
			ram_add(base, len);
			ramspec = 1;
		}
		else if (!strcmp(a, "--entry") && i + 1 < argc) { g_entry = (uint32_t)strtoul(argv[++i], NULL, 16); g_have_entry = 1; }
		else if (!strcmp(a, "--sp") && i + 1 < argc)      sp = (uint32_t)strtoul(argv[++i], NULL, 16);
		else if (!strcmp(a, "--vbr") && i + 1 < argc)     vbr = (uint32_t)strtoul(argv[++i], NULL, 16);
		else if (!strcmp(a, "--packet") && i + 1 < argc) {
			if (!pkt_add(argv[++i])) return 1;
		}
		else if (!strcmp(a, "--packet-file") && i + 1 < argc) {
			/* One packet per line, hex bytes, '#' starts a comment.
			 * A map is hundreds of packets, which a command line
			 * cannot carry. */
			char line[2048];
			FILE *pf = fopen(argv[++i], "r");
			if (!pf) { fprintf(stderr, "cannot read %s\n", argv[i]); return 1; }
			while (fgets(line, sizeof line, pf)) {
				char *c = strchr(line, '#');
				if (c) *c = 0;
				for (c = line; *c == ' ' || *c == '\t'; c++) ;
				if (*c == '\n' || *c == '\r' || !*c) continue;
				if (!pkt_add(c)) { fclose(pf); return 1; }
			}
			fclose(pf);
		}
		else if (!strcmp(a, "--wtrap") && i + 1 < argc) {
			char *c;
			g_wtrap_base = (uint32_t)strtoul(argv[++i], &c, 16);
			g_wtrap_len = (*c == ':') ? (uint32_t)strtoul(c + 1, NULL, 16) : 4;
		}
		else if (!strcmp(a, "--watch") && i + 1 < argc) {
			char *c;
			g_watch_base = (uint32_t)strtoul(argv[++i], &c, 16);
			g_watch_len = (*c == ':') ? (uint32_t)strtoul(c + 1, NULL, 16) : 0x1000;
		}
		else if (!strcmp(a, "--monitor")) {
			monitor_base = (i + 1 < argc && argv[i+1][0] != '-')
			             ? (uint32_t)strtoul(argv[++i], NULL, 16) : 0x02000400u;
		}
		else if (!strcmp(a, "--clock") && i + 1 < argc) {
			char *c;
			g_clock_addr = (uint32_t)strtoul(argv[++i], &c, 16);
			if (*c == ':') g_clock_div = (uint32_t)strtoul(c + 1, NULL, 0);
			if (!g_clock_div) g_clock_div = 1;
		}
		else if (!strcmp(a, "--sr") && i + 1 < argc)      sr = (uint32_t)strtoul(argv[++i], NULL, 16);
		else if (!strcmp(a, "--irq-level") && i + 1 < argc) irq_level = atoi(argv[++i]);
		else if (!strcmp(a, "--steps") && i + 1 < argc)   budget = strtoull(argv[++i], NULL, 0);
		else if (!strcmp(a, "--openbus") && i + 1 < argc) g_openbus = (uint32_t)strtoul(argv[++i], NULL, 16);
		else if (!strcmp(a, "--trace") && i + 1 < argc)   trace_n = strtoull(argv[++i], NULL, 0);
		else if (!strcmp(a, "--trace-from") && i + 1 < argc) trace_from = strtoull(argv[++i], NULL, 0);
		else if (!strcmp(a, "--top") && i + 1 < argc)     top = atoi(argv[++i]);
		else if (!strcmp(a, "--csv") && i + 1 < argc)     csv = argv[++i];
		else if (!strcmp(a, "--auto-override")) g_auto_override = 1;
		else if (!strcmp(a, "--set") && i + 1 < argc) {
			char *c;
			if (nset >= 16) { fprintf(stderr, "too many --set" "\n"); return 1; }
			set_addr[nset] = (uint32_t)strtoul(argv[++i], &c, 16);
			set_val[nset++] = (*c == '=') ? (uint32_t)strtoul(c + 1, NULL, 16) : 0;
		}
		else if (!strcmp(a, "--rio-dump") && i + 1 < argc) g_riodump = argv[++i];
		else if (!strcmp(a, "--rio-baud") && i + 1 < argc) g_rio_baud = (unsigned)strtoul(argv[++i], NULL, 0);
		else if (!strcmp(a, "--rio-port") && i + 1 < argc) {
			if (!rioport_open(argv[++i])) { fprintf(stderr, "--rio-port wants HOST:PORT\n"); return 1; }
		}
		else if (!strcmp(a, "--mesh") && i + 1 < argc)
			g_mesh_id = (uint32_t)strtoul(argv[++i], NULL, 0);
		else if (!strcmp(a, "--mesh-all")) g_mesh_all = 1;
		else if (!strcmp(a, "--peek") && i + 1 < argc) {
			char *c;
			if (g_peeks >= PEEKS) {
				printf("too many --peek: %d is the limit\n", PEEKS);
				return 2;
			}
			g_peek[g_peeks] = (uint32_t)strtoul(argv[++i], &c, 16);
			g_peekn[g_peeks] = (*c == ':') ? (uint32_t)strtoul(c + 1, NULL, 0) : 16;
			g_peeks++;
		}
		else if (!strcmp(a, "--rig-all")) g_rig_all = 1;
		else if (!strcmp(a, "--scene") && i + 1 < argc) g_scenefile = argv[++i];
		else if (!strcmp(a, "--scene-out") && i + 1 < argc) g_sceneout = argv[++i];
		else if (!strcmp(a, "--frame-out") && i + 1 < argc) g_frameout = argv[++i];
		else if (!strcmp(a, "--mech-dump") && i + 1 < argc) { g_mechdump_path = argv[++i]; g_capture = 1; }
		else if (!strcmp(a, "--record") && i + 1 < argc) { g_recpath = argv[++i]; g_capture = 1; }
		else if (!strcmp(a, "--share-view")) g_share_view = 1;
		else if (!strcmp(a, "--snap") && i + 1 < argc) {
			char path[512];
			unsigned base, len, every;
			if (sscanf(argv[++i], "%x:%u:%u:%511s", &base, &len, &every, path) != 4 || !len || !every) {
				printf("--snap wants ADDR:LEN:EVERY:FILE\n");
				return 1;
			}
			g_snap_base = base; g_snap_len = len; g_snap_every = every;
			snprintf(g_snap_path, sizeof g_snap_path, "%s", path);
			g_snap = 1;
		}
		/* SDL's dummy driver: the windows exist, nobody sees them, and
		 * nothing waits for them to be closed. */
		else if (!strcmp(a, "--headless")) { putenv("SDL_VIDEODRIVER=dummy"); putenv("BATTLEPOD_NO_HOLD=1"); }
		else if (!strcmp(a, "--frame-at") && i + 1 < argc) g_frame_at = atoi(argv[++i]);
		else if (!strcmp(a, "--scene-drop") && i + 1 < argc) g_scenedrop = atoi(argv[++i]);
		else if (!strcmp(a, "--amiga") && i + 1 < argc) g_amiga = argv[++i];
		else if (!strcmp(a, "--scene-view") && i + 3 < argc) {
			g_sceneturn = (float)atof(argv[++i]);
			g_scenepitch = (float)atof(argv[++i]);
			g_scenezoom = (float)atof(argv[++i]);
		}
		else if (!strcmp(a, "--rig") && i + 1 < argc)
			g_rig_id = (uint32_t)strtoul(argv[++i], NULL, 0);
#ifdef BATTLEPOD_SDL
		else if (!strcmp(a, "--live")) {
			g_live = 1;
			if (i + 1 < argc && argv[i + 1][0] != '-') g_liveframes = argv[++i];
		}
		else if (!strcmp(a, "--live-pod")) {
			/* The main view shows the pod's own frames and the
			 * keyboard is its panel; see live_key. */
			g_live = 1;
			g_capture = 1;
			g_realtime = 1;
		}
#endif
		else if (!strcmp(a, "--frame-gap") && i + 1 < argc) {
			g_frame_gap = atoi(argv[++i]);
			if (g_frame_gap < 1) g_frame_gap = 1;
		}
		else if (!strcmp(a, "--set-at") && i + 2 < argc && g_setats < TAPS) {
			char *c;
			g_setat_pc[g_setats] = (uint32_t)strtoul(argv[++i], NULL, 16);
			g_setat_addr[g_setats] = (uint32_t)strtoul(argv[++i], &c, 16);
			g_setat_val[g_setats] = (*c == '=') ? (uint32_t)strtoul(c + 1, NULL, 16) : 0;
			g_setats++;
		}
		else if (!strcmp(a, "--tap") && i + 1 < argc) {
			/* Silently dropping the ninth tap cost an afternoon: the
			 * run looked like the call sites were never reached when
			 * the taps for them had never been installed. */
			if (g_taps >= TAPS) {
				printf("too many --tap: %d is the limit\n", TAPS);
				return 2;
			}
			g_tap[g_taps++] = (uint32_t)strtoul(argv[++i], NULL, 16);
		}
		else if (!strcmp(a, "--tap-dump") && i + 2 < argc) {
			g_tapoff = (int32_t)strtol(argv[++i], NULL, 0);
			g_tapdump = (uint32_t)strtoul(argv[++i], NULL, 0);
		}
		else if (!strcmp(a, "--rstub") && i + 1 < argc) {
			g_rstub = (uint32_t)strtoul(argv[++i], NULL, 16);
		}
		else if (!strcmp(a, "--vmtrace")) {
			g_vmtrace = (i + 1 < argc && argv[i+1][0] != '-')
			          ? (uint32_t)strtoul(argv[++i], NULL, 16) : VMTRACE_PC;
		}
		else if (!strcmp(a, "--rirq")) {
			g_rirq = 5;
			if (i + 1 < argc && argv[i+1][0] != '-') {
				char *c;
				g_rirq = (int)strtol(argv[++i], &c, 10);
				if (*c == ':') g_rirq_delay = (int)strtol(c + 1, NULL, 10);
			}
		}
		else if (!strcmp(a, "--astub")) {
			g_astub = (i + 1 < argc && argv[i+1][0] != '-')
			        ? (uint32_t)strtoul(argv[++i], NULL, 16) : 0x50001000u;
		}
		else if (!strcmp(a, "--poke") && i + 1 < argc) {
			char *c;
			if (g_npoke >= MAXPOKE) { fprintf(stderr, "too many --poke" "\n"); return 1; }
			g_poke_addr[g_npoke] = (uint32_t)strtoul(argv[++i], &c, 16);
			g_poke_val[g_npoke++] = (*c == '=') ? (uint32_t)strtoul(c + 1, NULL, 16) : 0;
		}
		else if (!strcmp(a, "--tick") && i + 1 < argc) {
			if (g_ntick >= MAXTICK) { fprintf(stderr, "too many --tick" "\n"); return 1; }
			g_tick_addr[g_ntick++] = (uint32_t)strtoul(argv[++i], NULL, 16);
		}
		else if (!strcmp(a, "--duart") && i + 1 < argc) {
			g_duart = (uint32_t)strtoul(argv[++i], NULL, 16);
		}
		else if (!strcmp(a, "--duart-in") && i + 1 < argc) {
			g_in[1] = unescape(argv[++i]);
			g_inlen[1] = strlen(g_in[1]);
		}
		/* The other direction on the Remote I/O link: what the panel board
		 * sends the CPU. The stick, throttle and pedals arrive this way, and
		 * nothing has ever driven this receiver before, so the bytes are
		 * given as hex - a control value is not text. */
		else if (!strcmp(a, "--rio-late") && i + 1 < argc) g_rio_late = atoi(argv[++i]);
		else if (!strcmp(a, "--realtime")) g_realtime = 1;
		else if (!strcmp(a, "--no-idle")) g_idle = 0;
		else if (!strcmp(a, "--net") && i + 1 < argc) {
			if (!net_open(argv[++i])) { fprintf(stderr, "--net wants HOST:PORT\n"); return 1; }
			g_net = 1;
		}
		else if (!strcmp(a, "--net-node") && i + 1 < argc && g_setats + 2 <= TAPS) {
			/* This pod is node N: its address is net 1, node N, it
			 * sends broadcasts to the hub at node 0xFE, and it plays in
			 * game 1/0, which no pod is. A Mech's owner word is its
			 * pod's address; a hit on a Mech another pod owns goes to
			 * that pod as 0xBA, addressed to its node. A pod also
			 * forwards broadcasts not stamped with the game's address -
			 * and posts them too - so the hub drops what comes back to
			 * it forwarded (the origin at [4..5] is not the sender).
			 * Written once the event pump runs, as the monitor that
			 * read the DIP switch would have. */
			g_netnode = atoi(argv[++i]);
			g_setat_pc[g_setats] = 0x02122154;
			g_setat_addr[g_setats] = 0x0218AEB0;
			g_setat_val[g_setats++] = 0x010001FEu | ((uint32_t)(g_netnode & 0xFF) << 16);
			g_setat_pc[g_setats] = 0x02122154;
			g_setat_addr[g_setats] = 0x02179D30;
			g_setat_val[g_setats++] = 0x00000100u;
		}
		else if (!strcmp(a, "--send-log") && i + 1 < argc) {
			g_sendlog = fopen(argv[++i], "w");
			if (!g_sendlog) { fprintf(stderr, "cannot write %s\n", argv[i]); return 1; }
		}
		else if (!strcmp(a, "--rio-in") && i + 1 < argc) {
			static char buf[8192];
			const char *h = argv[++i];
			size_t n = 0;
			while (*h && n < sizeof buf) {
				char *e;
				long b;
				while (*h == ' ' || *h == ',') h++;
				if (!*h) break;
				b = strtol(h, &e, 16);
				if (e == h) break;
				buf[n++] = (char)b;
				h = e;
			}
			g_in[0] = buf;
			g_inlen[0] = (uint32_t)n;
		}
		else if (!strcmp(a, "--dis") && i + 1 < argc) {
			char *c;
			dis_at = (uint32_t)strtoul(argv[++i], &c, 16);
			if (*c == ':') dis_n = atoi(c + 1);
		}
		else if (!strcmp(a, "--cpu") && i + 1 < argc) {
			cpu_name = argv[++i];
			if      (!strcmp(cpu_name, "68020")) cpu = M68K_CPU_TYPE_68020;
			else if (!strcmp(cpu_name, "68030")) cpu = M68K_CPU_TYPE_68030;
			else if (!strcmp(cpu_name, "68040")) cpu = M68K_CPU_TYPE_68040;
			else { fprintf(stderr, "--cpu wants 68020, 68030 or 68040\n"); return 1; }
		}
		else if (a[0] == '-') { fprintf(stderr, "unknown option %s\n", a); return 1; }
		else script = a;
	}

	if (!script) { usage(); return 1; }

	if (g_astub) ram_add(g_astub, ASTUB_LEN);

	if (g_rirq) ram_add(RIRQ_CSR & ~0xFFu, 0x100);

	if (g_rstub) {
		ram_add(RSTUB_TI_BASE, RSTUB_TI_LEN);
		ram_add(g_rstub, RSTUB_WINDOW);
		ram_add(RSTUB_HEAP_68K, RSTUB_HEAP_LEN);
	}

	if (!ramspec) {
		ram_add(0x02000000, 0x01000000);	/* cockpit CPU board RAM */
		ram_add(0x40000000, 0x00100000);	/* window onto the Amiga board */
	}

	printf("battlepod phase 0 - %s\n\n", script);
	if (!load_script(script)) return 1;
	if (!load_images()) return 1;
	for (i = 0; i < nset; i++) {
		ram_add(set_addr[i], 4);
		m68k_write_memory_32(set_addr[i], set_val[i]);
		printf("  set %08X = %08X\n", set_addr[i], set_val[i]);
	}

	/* The secondary display runs instead of the cockpit firmware, not beside
	 * it: a different program for a different board, and the first time
	 * anything here has run one. */
	if (g_amiga) {
		if (!amiga_load(g_amiga)) return 1;
		g_entry = 0;
		g_have_entry = 1;
	}

	if (!g_have_entry) { fprintf(stderr, "no Go_Address in script and no --entry\n"); return 1; }

	if (dis_at) {
		printf("\ndisassembly at %08X\n", dis_at);
		disasm_at(dis_at, dis_n);
		return 0;
	}

	m68k_init();
	m68k_set_cpu_type(cpu);
	m68k_pulse_reset();		/* reads vectors from 0; logged, then overridden */
	m68k_execute(1);		/* drains RESET_CYCLES; executes nothing */
	m68k_set_reg(M68K_REG_PC, g_entry);
	m68k_set_reg(M68K_REG_SP, sp);
	m68k_set_reg(M68K_REG_SR, sr);
	m68k_set_reg(M68K_REG_VBR, vbr);
	g_vbr = vbr;
	if (monitor_base) mon_install(monitor_base);
	if (g_astub) poke32(g_astub, ASTUB_SIG);

	if (g_rstub) {
		m68k_write_memory_32(RSTUB_PTR, g_rstub - TI_TO_68K);
		m68k_write_memory_32(RSTUB_FLAG, RSTUB_MAGIC);
	}

	/* Reset's vector fetch is not the pod's doing; don't pollute the report. */
	memset(g_hit, 0, sizeof g_hit);
	g_nhit = g_hit_dropped = g_reads_total = g_writes_total = g_vector_hit = 0;

	printf("\ncpu %s%s\n", cpu_name,
	       cpu == M68K_CPU_TYPE_68040
	         ? "  (board is a 68020+68881; Musashi enables its FPU on the 040 profile only)"
	         : "  (no FPU: Musashi enables FPU ops on the 040 profile only)");
	printf("entry %08X, sp %08X, vbr %08X, sr %04X, openbus %08X\n",
	       g_entry, sp, vbr, sr, g_openbus);
	printf("budget %llu instructions, duart irq level %d\n",
	       (unsigned long long)budget, irq_level);
#ifdef BATTLEPOD_SDL
	if (g_live && !live_open(g_liveframes)) return 1;
#endif
	if (g_recpath) rec_open();
	g_rio_byte = g_rio_baud ? (uint32_t)((uint64_t)g_clock_div * 1000 / g_rio_baud) : 0;
	if (g_riodump) {			/* (%d in the name: the pod's node, as --record's) */
		static char rp[512];
		snprintf(rp, sizeof rp, g_riodump, g_netnode);
		g_riodump = rp;
	}
	if (g_riodump && !(g_riodump_f = fopen(g_riodump, "wb")))
		fprintf(stderr, "cannot write %s\n", g_riodump);
	printf("running...\n\n");

	for (step = 0; step < budget; step++) {
		pc = m68k_get_reg(NULL, M68K_REG_PC);

		{
			int lvl = duart_irq() ? irq_level : 0;
			if (g_rirq_pending > 1) g_rirq_pending--;
			if (rirq_asserted() && g_rirq > lvl) lvl = g_rirq;
			m68k_set_irq((unsigned)lvl);
		}
		if ((step % g_clock_div) == 0) clock_tick();
		if (g_txbusy) g_txbusy--;
		if (g_net && (step & 0xFFF) == 0) { net_poll(g_clock_val); seccom_drain(); }
		if ((step & 0xFFF) == 0) {
			if (g_rp_sock != NET_BAD) rioport_poll(g_clock_val);
			if (g_rio_all_r.cur != g_rio_tx) rio_feed(&g_rio_all_r, &g_rio_all);
		}
		if (g_realtime && (step & 0xFFF) == 0) realtime_pace();
		if (g_rec && (step & 0xFFF) == 0) rec_poll();
		if (g_snap && (step & 0xFFF) == 0) snap_poll();
		if (g_prof_on && (step & 0xFFF) == 0) {
			if (g_prof_on < 0) g_prof_on = getenv("BATTLEPOD_PROFILE") != NULL;
			if (g_prof_on) prof_sample(pc);
		}
		if (g_monstub && (pc - g_monstub) < MON_SLOTS * MON_STUB_SZ &&
		    !((pc - g_monstub) % MON_STUB_SZ)) {
			uint32_t slot = (pc - g_monstub) / MON_STUB_SZ;
			g_moncall[slot]++;
			if (slot == MON_SLOT_RECV) mon_recv_polled();
			if (slot == MON_SLOT_SEND) mon_send_called();
		}

		if (g_vmtrace && pc == g_vmtrace && g_vmtrace_n < VMTRACE_MAX) {
			uint32_t a6 = m68k_get_reg(NULL, M68K_REG_A6);
			g_vmpcs[g_vmtrace_n] = m68k_read_memory_32(a6 + VMTRACE_FRAME_PC);
			g_vmops[g_vmtrace_n++] =
				(uint8_t)m68k_get_reg(NULL, M68K_REG_D0);
		}

		if (g_taps || g_setats) tap_check(pc);

#ifdef BATTLEPOD_SDL
		if (g_live && step % LIVE_EVERY == 0) {
			live_pump(step);
			if (g_quit) { stop = "window closed"; break; }
		}
#endif
		/* The main loop is a busy loop (0x02138A64): Get_Event (0x02122154)
		 * returns 0 when nothing is due, and it is called again at once.
		 * On the 68020 that was free; here it is a core per pod. A pod
		 * running in real time sleeps a millisecond there instead - its
		 * clock still the wall's, its inputs still polled - which is all
		 * the difference it can see. (Both titles: the same ROM.) */
		if (pc == IDLE_PC && g_idle && (g_realtime || LIVE_ON) && idle_due(step)) {
			/* The devices keep time by instructions - the timebase ticks
			 * every g_clock_div, a serial byte takes g_txbusy, the
			 * renderer's line g_rirq_pending - so the instructions this
			 * pause stands for are counted off them, as if the CPU had
			 * spun here through them, which is all it would have done. */
			uint64_t k = IDLE_SKIP, n = (step + k) / g_clock_div - step / g_clock_div;
			while (n--) clock_tick();
			g_txbusy = g_txbusy > k ? g_txbusy - (uint32_t)k : 0;
			if (g_rirq_pending > 1) g_rirq_pending = (uint64_t)g_rirq_pending > k + 1 ? g_rirq_pending - (int)k : 1;
			step += k;
			idle_wait();
			if (g_realtime) realtime_pace();
			if (g_net) { net_poll(g_clock_val); seccom_drain(); }
#ifdef BATTLEPOD_SDL
			if (g_live) {
				static Uint32 pumped;
				Uint32 now = SDL_GetTicks();
				if (now - pumped >= 8) {
					pumped = now;
					live_pump(step);
					if (g_quit) { stop = "window closed"; break; }
				}
			}
#endif
		}

		if (!mapped(pc)) { stop = "pc left mapped memory"; break; }
		if (g_vector_hit) { stop = "took an exception with no vector table"; break; }
		if (g_net_quit) { stop = "the hub said quit"; break; }

		if (trace_n && step >= trace_from && step < trace_from + trace_n) {
			char buf[128];
			m68k_disassemble(buf, pc, g_dis_cpu);
			printf("%8llu  %08X  %-40s", (unsigned long long)step, pc, buf);
			g_note_flag = 0;
			m68k_execute(1);
			if (g_note_flag) printf("  <- unmapped %08X", g_note_addr);
			printf("\n");
		} else {
			m68k_execute(1);
		}

		/* Spin detector. A narrow PC window alone is not enough - a memset
		 * loop looks identical - so also require the register file to come
		 * back unchanged across the block. A real wait-for-hardware loop
		 * makes no progress; a memset advances its pointer and counter. */
		if (pc < blk_lo) blk_lo = pc;
		if (pc > blk_hi) blk_hi = pc;
		if ((step & 0xFFFF) == 0xFFFF) {
			uint32_t regs[16];
			int r, same = 1;
			for (r = 0; r < 16; r++) regs[r] = m68k_get_reg(NULL, M68K_REG_D0 + r);
			for (r = 0; r < 16; r++) if (regs[r] != blk_regs[r]) { same = 0; break; }
			if (same && blk_have && blk_hi - blk_lo < 256) {
				stop = "spinning: narrow pc window, no register progress";
				break;
			}
			memcpy(blk_regs, regs, sizeof regs);
			blk_have = 1;
			blk_lo = 0xFFFFFFFFu; blk_hi = 0;
		}
	}

#ifdef BATTLEPOD_SDL
	/* (Told to quit by the hub - the race over - the cockpit closes; the
	 * hold is for a run that ran out on its own, to look at.) */
	if (g_live) { if (!g_net_quit) live_hold(step); live_close(); }
#endif
	if (g_rec) rec_close();
	printf("\nstopped after %llu instructions: %s\n", (unsigned long long)step, stop);
	printf("pc %08X  sp %08X  sr %04X\n",
	       m68k_get_reg(NULL, M68K_REG_PC), m68k_get_reg(NULL, M68K_REG_SP),
	       m68k_get_reg(NULL, M68K_REG_SR));
	printf("\ncode at the stop point\n");
	disasm_at(m68k_get_reg(NULL, M68K_REG_PPC), 8);

	if (g_vmtrace_n) {
		unsigned k;
		printf("\nmission opcodes executed: %u\n", g_vmtrace_n);
		for (k = 0; k < g_vmtrace_n; k++)
			printf("%08X:%02X%s", g_vmpcs[k], g_vmops[k],
			       (k % 8 == 7) ? "\n" : " ");
		if (g_vmtrace_n % 8) printf("\n");
	}

	if (g_rscmd) {
		printf("%srenderer commands: %d posted%s", "\n", g_rscmd, "\n");
		fwrite(g_rslog, 1, g_rsloglen, stdout);
	}

	if (g_mon) {
		int i, any = 0;
		printf("\nboot monitor services called (table at %08X)\n", g_mon);
		for (i = 0; i < MON_SLOTS; i++)
			if (g_moncall[i]) {
				printf("  +%02X  x%u\n", i * 4, g_moncall[i]);
				any = 1;
			}
		if (!any) printf("  none\n");
	}

	if (g_rig_id) {
		int n = rig_assemble(g_rig_id), i;
		printf("\nskeleton %u: %d parts, %d vertices, %d polygons\n",
		       g_rig_id, n, g_rig.nvert, g_rig.npoly);
		for (i = 0; i < n; i++)
			printf("   node %2d  model %3u  at %6.2f %6.2f %6.2f\n",
			       g_placed[i].node, g_placed[i].id, g_placed[i].at[0],
			       g_placed[i].at[1], g_placed[i].at[2]);
	}

	if (g_peeks) peek_report();
	if (g_scenefile) scene_report();
	if (g_frameout) frame_report();
	prof_report();
	if (g_idle_hits)
		printf("idle: %llu empty passes (%llu instructions each, on average), %llu sleeps\n",
		       (unsigned long long)g_idle_hits, (unsigned long long)(g_idle_gap / g_idle_hits),
		       (unsigned long long)g_idle_sleeps);
	if (g_pkt_queued)
		printf("\npackets: %u queued, the wire polled %d times\n",
		       g_pkt_queued, g_pkt_delivered);
	if (g_net)
		printf("net: %u datagrams in, %u packets out\n", g_net_in, g_net_out);
	if (g_sent)
		printf("packets: %u transmitted\n", g_sent);
	if (g_sendlog) fclose(g_sendlog);
	if (g_rig_all) rig_all();
	if (g_mesh_all) mesh_all();
	if (g_mesh_id) mesh_report();

	if (g_rio_tx && g_riodump) rio_dump(g_riodump);
	if (g_rp_sock != NET_BAD)
		printf("rio port: %u datagrams in, %u out\n", g_rp_in, g_rp_out);

	if (g_rio_tx) {
		uint32_t i, n = g_rio_tx < RIOCAP ? g_rio_tx : RIOCAP;
		printf("\nremote i/o: %u bytes sent on duart channel A\n", g_rio_tx);
		for (i = 0; i < n; i++) {
			if (i % 16 == 0) printf("  %04X ", i);
			printf(" %02X", g_riobuf[i]);
			if (i % 16 == 15 || i + 1 == n) printf("\n");
		}
		rio_report();
	}

	if (g_inlen[1])
		printf("\nconsole input: %u of %u bytes consumed\n",
		       (unsigned)g_inpos[1], (unsigned)g_inlen[1]);

	if (g_conlen) {
		printf("\nconsole output (%u bytes)\n", (unsigned)g_conlen);
		printf("----------------------------------------------------------------\n");
		fwrite(g_conbuf, 1, g_conlen, stdout);
		printf("\n----------------------------------------------------------------\n");
	}

	report(top, csv);
	return 0;
}
