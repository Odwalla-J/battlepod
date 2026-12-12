/* The audio board, played. (Included by battlepod.c's cockpit section.)
 *
 * The board is a sample player, and the 68020 drives it through shared memory
 * rather than the ring: after the download, eight 20-byte voices sit at board
 * +0x90, +0xA4, ... and the ROM's allocator (0x021495A8) writes them directly:
 *
 *   +0x00  trigger count - one more for every new note
 *   +0x04  volume, 0..64 times 0x3FFFFF: 1.0 is 2^28
 *   +0x08  sound number, a type 6 record of the .dld
 *   +0x0C  step, 0x1000000 / pitch: 1.0 is 0x10000 (pitch 256)
 *   +0x10  busy - set by the 68020 when it starts a note; the board clears it
 *          when a note ends, and the allocator takes a clear voice first
 *
 * The samples come out of the .dld itself, which the load script put at
 * 0x02D00000 (both titles): records tagged A5A5, and a type 6 is
 *   A5A5 0006, id, rate, length, then `length` big-endian 16-bit samples
 * where the rate is a fraction of the board's 32 kHz in 16.16 (0xB066 is
 * 22050 Hz, 0x5833 11025).
 *
 * What is not in memory is which sounds loop; the DSP's program decides. The
 * allocator's second bank (voices 4-7) is what the 68020 holds and steers, so
 * those loop until silenced; the first bank (0-3) plays once and frees its
 * voice, as the board would. */

#define SND_RATE    32000
#define SND_VOICES  8
#define SND_DLD     0x02D00000u
#define SND_MAXID   256

static uint32_t g_astub;		/* (defined with the audio stub, below) */

static struct snd_sample { uint32_t at, len; double rate; } g_snd[SND_MAXID];
static int g_snd_loaded, g_snd_on;
static SDL_AudioDeviceID g_snd_dev;
static float g_snd_gain = 0.6f;
static struct snd_voice {
	uint32_t seq, id, vol, step;
	int playing;
	double pos;
} g_sv[SND_VOICES];

static void snd_open(void)
{
	SDL_AudioSpec want, have;
	int vol = ini_int("sound", "volume", 80);

	if (!ini_int("sound", "enabled", 1) || !g_astub) return;
	if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
		fprintf(stderr, "no sound: %s\n", SDL_GetError());
		return;
	}
	memset(&want, 0, sizeof want);
	want.freq = SND_RATE;
	want.format = AUDIO_S16SYS;
	want.channels = 2;
	want.samples = 512;
	g_snd_dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
	if (!g_snd_dev) {
		fprintf(stderr, "no sound device: %s\n", SDL_GetError());
		return;
	}
	g_snd_gain = 0.6f * (vol < 0 ? 0 : vol > 100 ? 100 : vol) / 100.0f;
	SDL_PauseAudioDevice(g_snd_dev, 0);
	g_snd_on = 1;
}

static void snd_close(void)
{
	if (g_snd_dev) SDL_CloseAudioDevice(g_snd_dev);
	g_snd_dev = 0;
	g_snd_on = 0;
}

/* The samples, by walking the .dld's records where it was loaded. */
static void snd_load(void)
{
	uint32_t at = SND_DLD, end = SND_DLD + 0x200000u;
	int n = 0;

	g_snd_loaded = 1;
	while (at + 16 <= end) {
		uint32_t tag = m68k_read_memory_32(at);
		if ((tag >> 16) != 0xA5A5) { at += 2; continue; }
		switch (tag & 0xFFFF) {
		case 0:				/* the end */
			at = end;
			break;
		case 6: {
			uint32_t id = m68k_read_memory_32(at + 4), rate = m68k_read_memory_32(at + 8);
			uint32_t len = m68k_read_memory_32(at + 12);
			if (id < SND_MAXID && len && len < 0x100000u) {
				g_snd[id].at = at + 16;
				g_snd[id].len = len;
				g_snd[id].rate = rate / 65536.0;
				n++;
			}
			at += 16 + len * 2;
			break;
		}
		default:
			at += 4;
		}
	}
	printf("sound: %d samples\n", n);
}

static float snd_at(const struct snd_sample *s, double pos)
{
	uint32_t i = (uint32_t)pos;
	float f = (float)(pos - i);
	int16_t a = (int16_t)m68k_read_memory_16(s->at + i * 2);
	int16_t b = i + 1 < s->len ? (int16_t)m68k_read_memory_16(s->at + (i + 1) * 2) : a;
	return (a + (b - a) * f) / 32768.0f;
}

/* Called from the cockpit's pump: read the voices, keep ~60 ms queued. */
static void snd_pump(void)
{
	static int16_t buf[SND_RATE / 10 * 2];
	uint32_t queued, want, i;
	int k;

	if (!g_snd_on) return;
	if ((m68k_read_memory_32(g_astub) & 0xFF) == 0) return;	/* not downloaded yet */
	if (!g_snd_loaded) snd_load();

	for (k = 0; k < SND_VOICES; k++) {
		uint32_t b = g_astub + 0x90 + k * 0x14, seq = m68k_read_memory_32(b);
		uint32_t vol = m68k_read_memory_32(b + 4), id = m68k_read_memory_32(b + 8);
		uint32_t step = m68k_read_memory_32(b + 12), busy = m68k_read_memory_32(b + 16);
		struct snd_voice *v = &g_sv[k];
		if (seq != v->seq && busy) {
			v->seq = seq;
			v->id = id;
			v->pos = 0;
			v->playing = id < SND_MAXID && g_snd[id].len;
		}
		v->seq = seq;
		v->vol = vol;
		v->step = step;
		if (!busy) v->playing = 0;
	}

	queued = SDL_GetQueuedAudioSize(g_snd_dev) / 4;
	want = SND_RATE * 60 / 1000;
	if (queued >= want) return;
	want -= queued;
	if (want > SND_RATE / 10) want = SND_RATE / 10;
	for (i = 0; i < want; i++) {
		float mix = 0;
		for (k = 0; k < SND_VOICES; k++) {
			struct snd_voice *v = &g_sv[k];
			const struct snd_sample *s;
			if (!v->playing) continue;
			s = &g_snd[v->id];
			mix += snd_at(s, v->pos) * (v->vol / 268435456.0f);
			v->pos += s->rate * (v->step / 65536.0);
			if (v->pos >= s->len) {
				/* The allocator's two banks: voices 0-3 (its table at
				 * 0x023A9956) carry what is fired and forgotten - hits,
				 * clicks, the race's calls - and 4-7 (0x023A9986) what
				 * the 68020 holds and steers: engines, the hum. A note
				 * in the second bank runs until the 68020 silences it. */
				int loop = k >= 4;
				if (loop) {
					v->pos -= s->len;
				} else {
					v->playing = 0;
					m68k_write_memory_32(g_astub + 0x90 + k * 0x14 + 0x10, 0);
				}
			}
		}
		mix *= g_snd_gain;
		if (mix > 1) mix = 1;
		if (mix < -1) mix = -1;
		buf[i * 2] = buf[i * 2 + 1] = (int16_t)(mix * 32767);
	}
	SDL_QueueAudio(g_snd_dev, buf, want * 4);
	{
		/* BATTLEPOD_SNDOUT=FILE: what was played, raw 32 kHz stereo s16 */
		static FILE *f;
		static int tried;
		if (!tried) {
			const char *p = getenv("BATTLEPOD_SNDOUT");
			tried = 1;
			if (p) f = fopen(p, "wb");
		}
		if (f) { fwrite(buf, 4, want, f); fflush(f); }
	}
}
