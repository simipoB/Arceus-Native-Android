// The PC checks have no frame generator: the functions nvn_lsfg.h names, never called there (gfx/nvn/zerofg/zerofg_c.h). No header: only the names have to link
void *zfg_create(void) { return 0; }
int zfg_resize(void) { return -1; }
int zfg_interpolate(void) { return -1; }
