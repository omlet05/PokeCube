/*
 * pgp_plus_plus.h — Pokémon GO Plus + (PGP+) protocol, ECDSA/cert handshake,
 * GATT service definitions, and model-matched dispatch helpers.
 *
 * Prewritten infrastructure for porting PokéCube to a dumped Pokémon GO Plus +
 * (nRF52 + external SPI flash). Fill in your dumped MAC, certificate, and
 * ECDSA private key in main/secrets.c, and verify any TODO(PGP+_DUMP) UUIDs or
 * opcodes against your dump/BLE capture.
 */

#ifndef POKECUBE_PGP_PLUS_PLUS_H
#define POKECUBE_PGP_PLUS_PLUS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef ESP_PLATFORM
#include "esp_gatt_defs.h"
#include "esp_gatts_api.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------------------
 * Device model identification (matched per-slot and per-connection).
 * ------------------------------------------------------------------------- */
typedef enum {
    PGP_MODEL_UNKNOWN   = 0,
    PGP_MODEL_CLASSIC   = 1, /* Classic 2016 Pokemon GO Plus (Dialog DA14580) */
    PGP_MODEL_PLUS_PLUS = 2, /* 2023 Pokemon GO Plus + (Nordic nRF52) */
} pgp_device_model_t;

/* ---------------------------------------------------------------------------
 * GO Plus + ball-type selection for auto-throw / manual-throw.
 * ------------------------------------------------------------------------- */
typedef enum {
    PGP_PP_BALL_POKE  = 0,
    PGP_PP_BALL_GREAT = 1,
    PGP_PP_BALL_ULTRA = 2,
} pgp_pp_ball_type_t;

/* ---------------------------------------------------------------------------
 * GO Plus + certificate/ECDSA handshake states.
 * ------------------------------------------------------------------------- */
typedef enum {
    PGP_PP_CERT_IDLE                = 0,
    PGP_PP_CERT_CHALLENGE_SENT      = 1,
    PGP_PP_CERT_VERIFY_PENDING      = 2,
    PGP_PP_CERT_SESSION_KEY_PENDING = 3,
    PGP_PP_CERT_DONE                = 4,
} pgp_pp_cert_state_t;

/* ---------------------------------------------------------------------------
 * GO Plus + credential storage (populated by set_device() in secrets.c).
 * ------------------------------------------------------------------------- */
#define PGP_PP_CERT_MAX_LEN      512
#define PGP_PP_PRIV_KEY_LEN      32
#define PGP_PP_ECDSA_SIG_LEN     64
#define PGP_PP_CHALLENGE_LEN     32
#define PGP_PP_SESSION_KEY_LEN   16
#define PGP_PP_DEVICE_NAME       "Pokemon GO Plus +"

extern pgp_device_model_t DEVICE_MODEL;
extern uint8_t PGP_PP_CERT[PGP_PP_CERT_MAX_LEN];
extern size_t  PGP_PP_CERT_LEN;
extern uint8_t PGP_PP_PRIV_KEY[PGP_PP_PRIV_KEY_LEN];
extern uint8_t PGP_PP_DEVICE_KEY[16];

/* ---------------------------------------------------------------------------
 * Per-connection GO Plus + handshake & transport state.
 * ------------------------------------------------------------------------- */
typedef struct {
    pgp_pp_cert_state_t state;
    bool notify_enabled;
    bool button_notify_enabled;
    uint8_t cert_tx_buf[PGP_PP_CERT_MAX_LEN + 16];
    uint16_t cert_tx_len;
    uint8_t challenge[PGP_PP_CHALLENGE_LEN];
    uint8_t peer_nonce[16];
    uint8_t session_key[PGP_PP_SESSION_KEY_LEN];
    uint8_t ecdsa_sig[PGP_PP_ECDSA_SIG_LEN];
    pgp_pp_ball_type_t active_ball;
} pgp_pp_conn_state_t;

/* ---------------------------------------------------------------------------
 * Model detection & naming helpers (portable, PC-testable).
 * ------------------------------------------------------------------------- */
void pgp_pp_clear_credentials(void);
bool pgp_pp_credentials_configured(const uint8_t mac[6]);
const char *pgp_model_short_name(pgp_device_model_t model);
const char *pgp_model_ble_name(pgp_device_model_t model);

/* Ball type configuration */
pgp_pp_ball_type_t pgp_pp_get_ball_type(void);
void pgp_pp_set_ball_type(pgp_pp_ball_type_t ball);
const char *pgp_pp_ball_name(pgp_pp_ball_type_t ball);

/* ---------------------------------------------------------------------------
 * Portable crypto & handshake state machine (PC-testable + ESP-IDF mbedtls).
 * ------------------------------------------------------------------------- */
void pgp_pp_conn_reset(pgp_pp_conn_state_t *conn);

/* Sign `msg` (len bytes) with P-256 private key -> 64-byte (r || s) signature. */
bool pgp_pp_sign_ecdsa_p256(const uint8_t priv_key[PGP_PP_PRIV_KEY_LEN],
                            const uint8_t *msg, size_t msg_len,
                            uint8_t sig_out[PGP_PP_ECDSA_SIG_LEN]);

/* Prepare initial cert/challenge response when SFIDA_COMMANDS CCCD is enabled. */
bool pgp_pp_start_handshake(pgp_pp_conn_state_t *conn,
                            uint8_t notify_out[4]);

/* Process incoming CENTRAL_TO_SFIDA write; sets `out_done` when auth finishes. */
bool pgp_pp_process_handshake_write(pgp_pp_conn_state_t *conn,
                                    const uint8_t *data, size_t len,
                                    uint8_t notify_out[4],
                                    bool *out_send_notify,
                                    bool *out_done);

/* Advertising payloads for Pokemon GO Plus + */
const uint8_t *pgp_pp_get_raw_adv_data(size_t *out_len);
const uint8_t *pgp_pp_get_raw_scan_rsp_data(size_t *out_len);

#ifdef ESP_PLATFORM
/* ---------------------------------------------------------------------------
 * ESP-IDF GATT table & event dispatch for Pokemon GO Plus +
 * ------------------------------------------------------------------------- */
#define PLUS_PLUS_INST_ID 3

enum {
    IDX_PP_SVC,

    IDX_CHAR_PP_CENTRAL_TO_SFIDA,
    IDX_CHAR_PP_CENTRAL_TO_SFIDA_VAL,

    IDX_CHAR_PP_SFIDA_COMMANDS,
    IDX_CHAR_PP_SFIDA_COMMANDS_VAL,
    IDX_CHAR_PP_SFIDA_COMMANDS_CFG,

    IDX_CHAR_PP_SFIDA_TO_CENTRAL,
    IDX_CHAR_PP_SFIDA_TO_CENTRAL_VAL,

    IDX_CHAR_PP_LED,
    IDX_CHAR_PP_LED_VAL,

    IDX_CHAR_PP_BUTTON,
    IDX_CHAR_PP_BUTTON_VAL,
    IDX_CHAR_PP_BUTTON_CFG,

    IDX_CHAR_PP_BALL_TYPE,
    IDX_CHAR_PP_BALL_TYPE_VAL,

    IDX_CHAR_PP_SLEEP_SYNC,
    IDX_CHAR_PP_SLEEP_SYNC_VAL,

    PLUS_PLUS_LAST_IDX
};

extern const uint8_t GATTS_SERVICE_UUID_PLUS_PLUS[ESP_UUID_LEN_128];
extern const esp_gatts_attr_db_t gatt_db_plus_plus[PLUS_PLUS_LAST_IDX];
extern uint16_t plus_plus_handle_table[PLUS_PLUS_LAST_IDX];

bool pgp_pp_owns_handle(uint16_t handle);
const char *pgp_pp_char_name_from_handle(uint16_t handle);

esp_gatt_status_t pgp_pp_send_cert_read(esp_gatt_if_t gatts_if,
                                        pgp_pp_conn_state_t *conn,
                                        esp_ble_gatts_cb_param_t *param);

esp_gatt_status_t pgp_pp_handle_write(esp_gatt_if_t gatts_if,
                                      uint16_t conn_id,
                                      uint16_t handle,
                                      const uint8_t *data,
                                      uint16_t len,
                                      pgp_pp_conn_state_t *conn,
                                      bool *out_handshake_done);

esp_gatt_status_t pgp_pp_send_button_press(esp_gatt_if_t gatts_if,
                                           uint16_t conn_id,
                                           pgp_pp_ball_type_t ball);
#endif /* ESP_PLATFORM */

#ifdef __cplusplus
}
#endif

#endif /* POKECUBE_PGP_PLUS_PLUS_H */
