// C ABI of the audio shim (see audio_shim.c). All string getters return
// pointers owned by the shim, valid until the next call to the same getter.
#ifndef TINYASR_BLOOD_AUDIO_SHIM_H
#define TINYASR_BLOOD_AUDIO_SHIM_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int tasr_start(const char *asr_path, const char *vad_path, const char *lang);
void tasr_stop(void);
int tasr_set_lang(const char *lang);
void tasr_clear(void);
int tasr_retry(void);
void tasr_set_paused(int paused);
uint32_t tasr_version(void);

int tasr_lang_count(void);
const char *tasr_lang_at(uint32_t i);
const char *tasr_lang(void);
const char *tasr_status(void);
const char *tasr_error(void);
uint64_t tasr_snapshot(void);
const char *tasr_snapshot_committed(void);
const char *tasr_snapshot_partial(void);

float tasr_level(void);
int tasr_speaking(void);
float tasr_eou(void);
uint32_t tasr_bar_count(void);
float tasr_bar(uint32_t i);

int tasr_out_set_enabled(int on);
void tasr_out_set_paused(int paused);
int tasr_out_available(void);
const char *tasr_out_error(void);

int tasr_models_catalog_state(void);
int tasr_models_catalog_refresh(void);
const char *tasr_models_catalog_error(void);
int tasr_models_count(void);
const char *tasr_models_name(uint32_t i);
uint64_t tasr_models_size(uint32_t i);
int tasr_models_installed(const char *name);
int tasr_models_download_start(const char *name);
void tasr_models_download_cancel(void);
int tasr_models_download_state(void);
const char *tasr_models_download_name(void);
uint64_t tasr_models_download_done(void);
uint64_t tasr_models_download_total(void);
const char *tasr_models_download_error(void);
const char *tasr_models_dir(void);

#ifdef __cplusplus
}
#endif

#endif
