/*
 * audio_server.h 的签名级替身（仅主机语法检查用）。
 *
 * 对照 SDK 真实定义抄写：
 *   D:/SiFli-SDK/v2.5.1/middleware/audio/include/audio_server.h
 *     :107  typedef struct audio_client_base_t *audio_client_t;
 *     :110-137 audio_parameter_t（只保留我们用的字段，顺序一致）
 *     :196  audio_open
 *     :197  audio_open2
 *     :210  int audio_write(audio_client_t, uint8_t *, uint32_t);
 *     :217  #define AUDIO_IOCTL_FLUSH_TIME_MS 1
 *     :225  int audio_ioctl(audio_client_t, int, void *);
 *     :227  int audio_close(audio_client_t);
 *     :280  int audio_server_set_private_volume(audio_type_t, uint8_t);
 *     :281  uint8_t audio_server_get_private_volume(audio_type_t);
 */
#ifndef FOCUS_SDK_STUB_AUDIO_SERVER_H
#define FOCUS_SDK_STUB_AUDIO_SERVER_H

#include <stdint.h>

typedef struct audio_client_base_t *audio_client_t;
typedef int audio_type_t;
typedef int audio_rwflag_t;
typedef int audio_device_e;
/* :194 typedef int (*audio_server_callback_func)(audio_server_callback_cmt_t cmd, void *callback_userdata, uint32_t reserved); */
typedef int (*audio_server_callback_func)(int cmd, void *callback_userdata, uint32_t reserved);

#define AUDIO_TYPE_LOCAL_MUSIC  4
#define AUDIO_TX                1
#define AUDIO_DEVICE_SPEAKER    0
#define AUDIO_IOCTL_FLUSH_TIME_MS 1

typedef struct {
    uint8_t  codec;
    uint8_t  tsco;
    uint32_t write_samplerate;
    uint32_t write_cache_size;
    uint8_t  write_channnel_num;
    uint8_t  write_bits_per_sample;
    uint8_t  is_need_3a;
    uint8_t  disable_uplink_agc;
    uint8_t  is_bap_sink;
} audio_parameter_t;

audio_client_t audio_open2(audio_type_t audio_type, audio_rwflag_t rwflag,
                           audio_parameter_t *paramter,
                           audio_server_callback_func callback,
                           void *callback_userdata,
                           audio_device_e fixed_device);
int     audio_write(audio_client_t handle, uint8_t *data, uint32_t data_len);
int     audio_ioctl(audio_client_t handle, int cmd, void *parameter);
int     audio_close(audio_client_t handle);
int     audio_server_set_private_volume(audio_type_t audio_type, uint8_t volume);
uint8_t audio_server_get_private_volume(audio_type_t audio_type);

#endif /* FOCUS_SDK_STUB_AUDIO_SERVER_H */
