/* Test (b): switch-based state machine: integer arithmetic, a loop, a function call,
 * global and static variables, a pointer walk over an array, divide / modulo, shifts. */
enum { ST_IDLE, ST_HDR, ST_LEN, ST_DATA, ST_SUM, ST_ERR };

int sm_state;                 /* global */
int sm_frames;                /* global: good frames */
int sm_errors;                /* global: bad frames */
static int sm_len, sm_cnt;    /* static */
static unsigned sm_sum;       /* static */
int sm_buf[16];

static unsigned mix(unsigned h, int w)        /* small leaf function (may be inlined) */
{
    h = (h << 5) ^ (h >> 27) ^ (unsigned)w;
    return h * 31u + 7u;
}

int sm_avg(int *p, int n)                     /* pointer walk, loop, divide */
{
    int s = 0, *e = p + n;
    while (p < e)
        s += *p++;
    return n ? s / n : 0;
}

int sm_step(int w)
{
    switch (sm_state) {
    case ST_IDLE:
        if (w == 0x7E) sm_state = ST_HDR;
        break;
    case ST_HDR:
        sm_sum = mix(0x1234u, w);
        sm_state = (w & 1) ? ST_LEN : ST_ERR;
        break;
    case ST_LEN:
        sm_len = w % 17;
        sm_cnt = 0;
        sm_sum = mix(sm_sum, w);
        sm_state = (sm_len > 0 && sm_len <= 16) ? ST_DATA : ST_ERR;
        break;
    case ST_DATA:
        sm_buf[sm_cnt++] = w;
        sm_sum = mix(sm_sum, w);
        if (sm_cnt >= sm_len) sm_state = ST_SUM;
        break;
    case ST_SUM:
        if ((int)(sm_sum & 0xFFFF) == w) sm_frames++; else sm_errors++;
        sm_state = ST_IDLE;
        return sm_avg(sm_buf, sm_len);
    default:
        sm_errors++;
        sm_state = ST_IDLE;
        break;
    }
    return -1;
}

/* driver: feed n words, return a hash over all step results and the final counters */
unsigned sm_run(int *in, int n)
{
    unsigned h = 0;
    int i;
    for (i = 0; i < n; i++)
        h = mix(h, sm_step(in[i]));
    return mix(mix(h, sm_frames), sm_errors);
}
