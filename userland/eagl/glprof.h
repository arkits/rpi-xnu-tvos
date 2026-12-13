/* tvpi: the sampling profiler of the GL thread (glprof.c; boot-arg glprof=1) */
extern volatile int glprof_in_gl;
extern int glprof_on;
void glprof_gl_thread(void);
void glprof_start(void);
