/*
 * pgp_plus_plus.c — Pokémon GO Plus + (PGP+) protocol, ECDSA/cert handshake,
 * GATT attribute table, and model-matched dispatch implementation.
 */

#include "pgp_plus_plus.h"

#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_log.h"
#include "esp_random.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/ecdsa.h"
#include "mbedtls/ecp.h"
#include "mbedtls/entropy.h"
#include "mbedtls/sha256.h"
#endif

#ifdef ESP_PLATFORM
static const char *PP_TAG = "PGP_PP";
#endif

/* ---------------------------------------------------------------------------
 * Global credential buffers (populated by set_device() in secrets.c).
 * ------------------------------------------------------------------------- */
pgp_device_model_t DEVICE_MODEL = PGP_MODEL_UNKNOWN;
uint8_t PGP_PP_CERT[PGP_PP_CERT_MAX_LEN] = { 0 };
size_t  PGP_PP_CERT_LEN = 0;
uint8_t PGP_PP_PRIV_KEY[PGP_PP_PRIV_KEY_LEN] = { 0 };
uint8_t PGP_PP_DEVICE_KEY[16] = { 0 };

static pgp_pp_ball_type_t s_ball_type = PGP_PP_BALL_POKE;

/* ---------------------------------------------------------------------------
 * Advertising & Scan Response payloads for "Pokemon GO Plus +"
 * TODO(PGP+_DUMP): Verify manufacturer/service AD bytes against your
 * dumped GO Plus + advertising packet.
 * ------------------------------------------------------------------------- */
static const uint8_t s_pp_raw_adv_data[] = {
    /* Flags: LE General Discoverable, BR/EDR Not Supported */
    0x02, 0x01, 0x06,
    /* Complete Local Name: "Pokemon GO Plus +" (17 chars -> len 18 = 0x12) */
    0x12, 0x09,
    'P', 'o', 'k', 'e', 'm', 'o', 'n', ' ',
    'G', 'O', ' ', 'P', 'l', 'u', 's', ' ', '+',
    /* Service Data / Product ID placeholder (TODO(PGP+_DUMP): verify) */
    0x06, 0x20, 0x62, 0x04, 0xC5, 0x21, 0x01
};

static const uint8_t s_pp_raw_scan_rsp_data[] = {
    /* Flags */
    0x02, 0x01, 0x06,
    /* TX Power */
    0x02, 0x0a, 0xeb,
    /* Companion control service UUID (shared with PokeCube Companion) */
    0x11, 0x07,
    0x40, 0x8e, 0x0d, 0xef, 0x8e, 0x8b, 0x7f, 0xab,
    0x33, 0x44, 0x89, 0x5b, 0x09, 0x77, 0xe8, 0xbb
};

const uint8_t *pgp_pp_get_raw_adv_data(size_t *out_len)
{
    if (out_len != NULL) {
        *out_len = sizeof(s_pp_raw_adv_data);
    }
    return s_pp_raw_adv_data;
}

const uint8_t *pgp_pp_get_raw_scan_rsp_data(size_t *out_len)
{
    if (out_len != NULL) {
        *out_len = sizeof(s_pp_raw_scan_rsp_data);
    }
    return s_pp_raw_scan_rsp_data;
}

/* ---------------------------------------------------------------------------
 * Credential & model helpers
 * ------------------------------------------------------------------------- */
static bool buf_is_nonzero(const uint8_t *buf, size_t len)
{
    if (buf == NULL) return false;
    for (size_t i = 0; i < len; i++) {
        if (buf[i] != 0) return true;
    }
    return false;
}

void pgp_pp_clear_credentials(void)
{
    DEVICE_MODEL = PGP_MODEL_UNKNOWN;
    memset(PGP_PP_CERT, 0, sizeof(PGP_PP_CERT));
    PGP_PP_CERT_LEN = 0;
    memset(PGP_PP_PRIV_KEY, 0, sizeof(PGP_PP_PRIV_KEY));
    memset(PGP_PP_DEVICE_KEY, 0, sizeof(PGP_PP_DEVICE_KEY));
}

bool pgp_pp_credentials_configured(const uint8_t mac[6])
{
    if (!buf_is_nonzero(mac, 6)) {
        return false;
    }
    if (PGP_PP_CERT_LEN == 0 || PGP_PP_CERT_LEN > PGP_PP_CERT_MAX_LEN) {
        return false;
    }
    return buf_is_nonzero(PGP_PP_CERT, PGP_PP_CERT_LEN) &&
           buf_is_nonzero(PGP_PP_PRIV_KEY, PGP_PP_PRIV_KEY_LEN);
}

const char *pgp_model_short_name(pgp_device_model_t model)
{
    switch (model) {
        case PGP_MODEL_CLASSIC:   return "PGP";
        case PGP_MODEL_PLUS_PLUS: return "PGP+";
        default:                  return "NONE";
    }
}

const char *pgp_model_ble_name(pgp_device_model_t model)
{
    switch (model) {
        case PGP_MODEL_PLUS_PLUS: return PGP_PP_DEVICE_NAME;
        case PGP_MODEL_CLASSIC:
        default:                  return "Pokemon GO Plus";
    }
}

pgp_pp_ball_type_t pgp_pp_get_ball_type(void)
{
    return s_ball_type;
}

void pgp_pp_set_ball_type(pgp_pp_ball_type_t ball)
{
    if (ball <= PGP_PP_BALL_ULTRA) {
        s_ball_type = ball;
    }
}

const char *pgp_pp_ball_name(pgp_pp_ball_type_t ball)
{
    switch (ball) {
        case PGP_PP_BALL_GREAT: return "Great";
        case PGP_PP_BALL_ULTRA: return "Ultra";
        case PGP_PP_BALL_POKE:
        default:                return "Poke";
    }
}

/* ---------------------------------------------------------------------------
 * Per-connection state & ECDSA P-256 signing
 * ------------------------------------------------------------------------- */
void pgp_pp_conn_reset(pgp_pp_conn_state_t *conn)
{
    if (conn == NULL) return;
    memset(conn, 0, sizeof(*conn));
    conn->state = PGP_PP_CERT_IDLE;
    conn->active_ball = s_ball_type;
}

static void pp_fill_random(uint8_t *dst, size_t len)
{
#ifdef ESP_PLATFORM
    esp_fill_random(dst, len);
#else
    /* Deterministic fallback for PC unit tests */
    for (size_t i = 0; i < len; i++) {
        dst[i] = (uint8_t)(0xA5u ^ (uint8_t)(i * 17u));
    }
#endif
}

bool pgp_pp_sign_ecdsa_p256(const uint8_t priv_key[PGP_PP_PRIV_KEY_LEN],
                            const uint8_t *msg, size_t msg_len,
                            uint8_t sig_out[PGP_PP_ECDSA_SIG_LEN])
{
    if (priv_key == NULL || msg == NULL || msg_len == 0 || sig_out == NULL) {
        return false;
    }
    if (!buf_is_nonzero(priv_key, PGP_PP_PRIV_KEY_LEN)) {
        return false;
    }

#ifdef ESP_PLATFORM
    bool ok = false;
    uint8_t hash[32] = { 0 };
    mbedtls_ecdsa_context ctx;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context ctr_drbg;
    mbedtls_mpi r, s;

    mbedtls_ecdsa_init(&ctx);
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&ctr_drbg);
    mbedtls_mpi_init(&r);
    mbedtls_mpi_init(&s);

    const char *pers = "pokecube_pgp_pp";
    if (mbedtls_ctr_drbg_seed(&ctr_drbg, mbedtls_entropy_func, &entropy,
                              (const unsigned char *)pers, strlen(pers)) != 0) {
        goto cleanup;
    }

    if (mbedtls_ecp_group_load(&ctx.MBEDTLS_PRIVATE(grp), MBEDTLS_ECP_DP_SECP256R1) != 0) {
        goto cleanup;
    }
    if (mbedtls_mpi_read_binary(&ctx.MBEDTLS_PRIVATE(d), priv_key, PGP_PP_PRIV_KEY_LEN) != 0) {
        goto cleanup;
    }
    if (mbedtls_ecp_check_privkey(&ctx.MBEDTLS_PRIVATE(grp), &ctx.MBEDTLS_PRIVATE(d)) != 0) {
        goto cleanup;
    }

    if (mbedtls_sha256(msg, msg_len, hash, 0) != 0) {
        goto cleanup;
    }

    if (mbedtls_ecdsa_sign(&ctx.MBEDTLS_PRIVATE(grp), &r, &s,
                           &ctx.MBEDTLS_PRIVATE(d), hash, sizeof(hash),
                           mbedtls_ctr_drbg_random, &ctr_drbg) != 0) {
        goto cleanup;
    }

    if (mbedtls_mpi_write_binary(&r, sig_out, 32) != 0 ||
        mbedtls_mpi_write_binary(&s, sig_out + 32, 32) != 0) {
        goto cleanup;
    }

    ok = true;

cleanup:
    mbedtls_mpi_free(&r);
    mbedtls_mpi_free(&s);
    mbedtls_ctr_drbg_free(&ctr_drbg);
    mbedtls_entropy_free(&entropy);
    mbedtls_ecdsa_free(&ctx);
    memset(hash, 0, sizeof(hash));
    return ok;
#else
    /* PC unit test stub: deterministic non-zero signature derived from key+msg */
    for (size_t i = 0; i < PGP_PP_ECDSA_SIG_LEN; i++) {
        sig_out[i] = (uint8_t)(priv_key[i % PGP_PP_PRIV_KEY_LEN] ^ msg[i % msg_len] ^ (uint8_t)i);
    }
    return true;
#endif
}

bool pgp_pp_start_handshake(pgp_pp_conn_state_t *conn, uint8_t notify_out[4])
{
    if (conn == NULL || notify_out == NULL) {
        return false;
    }
    if (PGP_PP_CERT_LEN == 0 || PGP_PP_CERT_LEN > PGP_PP_CERT_MAX_LEN) {
        return false;
    }

    pp_fill_random(conn->challenge, sizeof(conn->challenge));

    /* Stage 0: present device certificate + initial challenge */
    conn->cert_tx_buf[0] = 0x00;
    conn->cert_tx_buf[1] = 0x00;
    conn->cert_tx_buf[2] = (uint8_t)((PGP_PP_CERT_LEN >> 8) & 0xFF);
    conn->cert_tx_buf[3] = (uint8_t)(PGP_PP_CERT_LEN & 0xFF);
    memcpy(conn->cert_tx_buf + 4, PGP_PP_CERT, PGP_PP_CERT_LEN);
    conn->cert_tx_len = (uint16_t)(4 + PGP_PP_CERT_LEN);

    notify_out[0] = 0x00;
    notify_out[1] = 0x00;
    notify_out[2] = 0x00;
    notify_out[3] = 0x00;

    conn->state = PGP_PP_CERT_CHALLENGE_SENT;
    return true;
}

bool pgp_pp_process_handshake_write(pgp_pp_conn_state_t *conn,
                                    const uint8_t *data, size_t len,
                                    uint8_t notify_out[4],
                                    bool *out_send_notify,
                                    bool *out_done)
{
    if (conn == NULL || data == NULL || len == 0 ||
        notify_out == NULL || out_send_notify == NULL || out_done == NULL) {
        return false;
    }

    *out_send_notify = false;
    *out_done = false;

    switch (conn->state) {
        case PGP_PP_CERT_CHALLENGE_SENT: {
            /* Central sends challenge/nonce to be signed by our ECDSA privkey */
            if (len < 16) {
                return false;
            }
            size_t copy_len = len > sizeof(conn->peer_nonce) ? sizeof(conn->peer_nonce) : len;
            memcpy(conn->peer_nonce, data, copy_len);

            if (!pgp_pp_sign_ecdsa_p256(PGP_PP_PRIV_KEY, data, len, conn->ecdsa_sig)) {
                return false;
            }

            conn->cert_tx_buf[0] = 0x01;
            conn->cert_tx_buf[1] = 0x00;
            conn->cert_tx_buf[2] = 0x00;
            conn->cert_tx_buf[3] = PGP_PP_ECDSA_SIG_LEN;
            memcpy(conn->cert_tx_buf + 4, conn->ecdsa_sig, PGP_PP_ECDSA_SIG_LEN);
            conn->cert_tx_len = 4 + PGP_PP_ECDSA_SIG_LEN;

            notify_out[0] = 0x01;
            notify_out[1] = 0x00;
            notify_out[2] = 0x00;
            notify_out[3] = 0x00;
            *out_send_notify = true;
            conn->state = PGP_PP_CERT_VERIFY_PENDING;
            return true;
        }

        case PGP_PP_CERT_VERIFY_PENDING: {
            /* Central sends encrypted/wrapped session key or confirmation */
            if (len < 4) {
                return false;
            }
            size_t key_copy = len >= 20 ? PGP_PP_SESSION_KEY_LEN : (len - 4);
            if (key_copy > PGP_PP_SESSION_KEY_LEN) {
                key_copy = PGP_PP_SESSION_KEY_LEN;
            }
            memcpy(conn->session_key, data + 4, key_copy);

            notify_out[0] = 0x02;
            notify_out[1] = 0x00;
            notify_out[2] = 0x00;
            notify_out[3] = 0x00;
            *out_send_notify = true;
            conn->state = PGP_PP_CERT_SESSION_KEY_PENDING;
            return true;
        }

        case PGP_PP_CERT_SESSION_KEY_PENDING: {
            /* Final handshake ack -> authenticated */
            notify_out[0] = 0x04;
            notify_out[1] = 0x00;
            notify_out[2] = 0x23;
            notify_out[3] = 0x00;
            *out_send_notify = true;
            *out_done = true;
            conn->state = PGP_PP_CERT_DONE;
            return true;
        }

        case PGP_PP_CERT_DONE:
            return true;

        default:
            return false;
    }
}

/* ---------------------------------------------------------------------------
 * ESP-IDF GATT Table & Handlers
 * ------------------------------------------------------------------------- */
#ifdef ESP_PLATFORM

static const uint16_t pp_primary_service_uuid = ESP_GATT_UUID_PRI_SERVICE;
static const uint16_t pp_char_decl_uuid = ESP_GATT_UUID_CHAR_DECLARE;
static const uint16_t pp_cccd_uuid = ESP_GATT_UUID_CHAR_CLIENT_CONFIG;

static const uint8_t pp_prop_read        = ESP_GATT_CHAR_PROP_BIT_READ;
static const uint8_t pp_prop_write       = ESP_GATT_CHAR_PROP_BIT_WRITE;
static const uint8_t pp_prop_read_write  = ESP_GATT_CHAR_PROP_BIT_READ | ESP_GATT_CHAR_PROP_BIT_WRITE;
static const uint8_t pp_prop_notify      = ESP_GATT_CHAR_PROP_BIT_NOTIFY;
static const uint8_t pp_cccd_default[2]  = { 0x00, 0x00 };
static const uint8_t pp_val_default[4]   = { 0x00, 0x00, 0x00, 0x00 };

/*
 * TODO(PGP+_DUMP): Replace/verify these 128-bit UUIDs against your dumped
 * Pokémon GO Plus + GATT table (captured via nRF Connect or SPI flash).
 * Base UUID here uses a distinct Plus+ namespace so it can coexist with
 * Classic PGP services in the same GATT server.
 */
const uint8_t GATTS_SERVICE_UUID_PLUS_PLUS[ESP_UUID_LEN_128] = {
    0x10, 0x9a, 0x93, 0xb9, 0xb5, 0x82, 0x4c, 0x5c,
    0xa3, 0x63, 0xcb, 0x67, 0x62, 0x04, 0xc5, 0x22
};
static const uint8_t GATTS_CHAR_UUID_PP_CENTRAL_TO_SFIDA[ESP_UUID_LEN_128] = {
    0x11, 0x9a, 0x93, 0xb9, 0xb5, 0x82, 0x4c, 0x5c,
    0xa3, 0x63, 0xcb, 0x67, 0x62, 0x04, 0xc5, 0x22
};
static const uint8_t GATTS_CHAR_UUID_PP_SFIDA_COMMANDS[ESP_UUID_LEN_128] = {
    0x12, 0x9a, 0x93, 0xb9, 0xb5, 0x82, 0x4c, 0x5c,
    0xa3, 0x63, 0xcb, 0x67, 0x62, 0x04, 0xc5, 0x22
};
static const uint8_t GATTS_CHAR_UUID_PP_SFIDA_TO_CENTRAL[ESP_UUID_LEN_128] = {
    0x13, 0x9a, 0x93, 0xb9, 0xb5, 0x82, 0x4c, 0x5c,
    0xa3, 0x63, 0xcb, 0x67, 0x62, 0x04, 0xc5, 0x22
};
static const uint8_t GATTS_CHAR_UUID_PP_LED[ESP_UUID_LEN_128] = {
    0x14, 0x9a, 0x93, 0xb9, 0xb5, 0x82, 0x4c, 0x5c,
    0xa3, 0x63, 0xcb, 0x67, 0x62, 0x04, 0xc5, 0x22
};
static const uint8_t GATTS_CHAR_UUID_PP_BUTTON[ESP_UUID_LEN_128] = {
    0x15, 0x9a, 0x93, 0xb9, 0xb5, 0x82, 0x4c, 0x5c,
    0xa3, 0x63, 0xcb, 0x67, 0x62, 0x04, 0xc5, 0x22
};
static const uint8_t GATTS_CHAR_UUID_PP_BALL_TYPE[ESP_UUID_LEN_128] = {
    0x16, 0x9a, 0x93, 0xb9, 0xb5, 0x82, 0x4c, 0x5c,
    0xa3, 0x63, 0xcb, 0x67, 0x62, 0x04, 0xc5, 0x22
};
static const uint8_t GATTS_CHAR_UUID_PP_SLEEP_SYNC[ESP_UUID_LEN_128] = {
    0x17, 0x9a, 0x93, 0xb9, 0xb5, 0x82, 0x4c, 0x5c,
    0xa3, 0x63, 0xcb, 0x67, 0x62, 0x04, 0xc5, 0x22
};

uint16_t plus_plus_handle_table[PLUS_PLUS_LAST_IDX] = { 0 };

const esp_gatts_attr_db_t gatt_db_plus_plus[PLUS_PLUS_LAST_IDX] = {
    [IDX_PP_SVC] = {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *)&pp_primary_service_uuid, ESP_GATT_PERM_READ,
         ESP_UUID_LEN_128, ESP_UUID_LEN_128, (uint8_t *)GATTS_SERVICE_UUID_PLUS_PLUS}
    },

    [IDX_CHAR_PP_CENTRAL_TO_SFIDA] = {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *)&pp_char_decl_uuid, ESP_GATT_PERM_READ,
         sizeof(uint8_t), sizeof(uint8_t), (uint8_t *)&pp_prop_write}
    },
    [IDX_CHAR_PP_CENTRAL_TO_SFIDA_VAL] = {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_128, (uint8_t *)GATTS_CHAR_UUID_PP_CENTRAL_TO_SFIDA,
         ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE,
         512, sizeof(pp_val_default), (uint8_t *)pp_val_default}
    },

    [IDX_CHAR_PP_SFIDA_COMMANDS] = {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *)&pp_char_decl_uuid, ESP_GATT_PERM_READ,
         sizeof(uint8_t), sizeof(uint8_t), (uint8_t *)&pp_prop_notify}
    },
    [IDX_CHAR_PP_SFIDA_COMMANDS_VAL] = {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_128, (uint8_t *)GATTS_CHAR_UUID_PP_SFIDA_COMMANDS, ESP_GATT_PERM_READ,
         64, sizeof(pp_val_default), (uint8_t *)pp_val_default}
    },
    [IDX_CHAR_PP_SFIDA_COMMANDS_CFG] = {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *)&pp_cccd_uuid, ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE,
         sizeof(uint16_t), sizeof(pp_cccd_default), (uint8_t *)pp_cccd_default}
    },

    [IDX_CHAR_PP_SFIDA_TO_CENTRAL] = {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *)&pp_char_decl_uuid, ESP_GATT_PERM_READ,
         sizeof(uint8_t), sizeof(uint8_t), (uint8_t *)&pp_prop_read}
    },
    [IDX_CHAR_PP_SFIDA_TO_CENTRAL_VAL] = {
        {ESP_GATT_RSP_BY_APP},
        {ESP_UUID_LEN_128, (uint8_t *)GATTS_CHAR_UUID_PP_SFIDA_TO_CENTRAL, ESP_GATT_PERM_READ,
         512, sizeof(pp_val_default), (uint8_t *)pp_val_default}
    },

    [IDX_CHAR_PP_LED] = {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *)&pp_char_decl_uuid, ESP_GATT_PERM_READ,
         sizeof(uint8_t), sizeof(uint8_t), (uint8_t *)&pp_prop_write}
    },
    [IDX_CHAR_PP_LED_VAL] = {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_128, (uint8_t *)GATTS_CHAR_UUID_PP_LED,
         ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE,
         128, sizeof(pp_val_default), (uint8_t *)pp_val_default}
    },

    [IDX_CHAR_PP_BUTTON] = {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *)&pp_char_decl_uuid, ESP_GATT_PERM_READ,
         sizeof(uint8_t), sizeof(uint8_t), (uint8_t *)&pp_prop_notify}
    },
    [IDX_CHAR_PP_BUTTON_VAL] = {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_128, (uint8_t *)GATTS_CHAR_UUID_PP_BUTTON, ESP_GATT_PERM_READ,
         16, sizeof(pp_val_default), (uint8_t *)pp_val_default}
    },
    [IDX_CHAR_PP_BUTTON_CFG] = {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *)&pp_cccd_uuid, ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE,
         sizeof(uint16_t), sizeof(pp_cccd_default), (uint8_t *)pp_cccd_default}
    },

    [IDX_CHAR_PP_BALL_TYPE] = {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *)&pp_char_decl_uuid, ESP_GATT_PERM_READ,
         sizeof(uint8_t), sizeof(uint8_t), (uint8_t *)&pp_prop_read_write}
    },
    [IDX_CHAR_PP_BALL_TYPE_VAL] = {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_128, (uint8_t *)GATTS_CHAR_UUID_PP_BALL_TYPE,
         ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE,
         4, sizeof(pp_val_default), (uint8_t *)pp_val_default}
    },

    [IDX_CHAR_PP_SLEEP_SYNC] = {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *)&pp_char_decl_uuid, ESP_GATT_PERM_READ,
         sizeof(uint8_t), sizeof(uint8_t), (uint8_t *)&pp_prop_read_write}
    },
    [IDX_CHAR_PP_SLEEP_SYNC_VAL] = {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_128, (uint8_t *)GATTS_CHAR_UUID_PP_SLEEP_SYNC,
         ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE,
         64, sizeof(pp_val_default), (uint8_t *)pp_val_default}
    },
};

bool pgp_pp_owns_handle(uint16_t handle)
{
    if (handle == 0) return false;
    for (int i = 0; i < PLUS_PLUS_LAST_IDX; i++) {
        if (plus_plus_handle_table[i] == handle) {
            return true;
        }
    }
    return false;
}

const char *pgp_pp_char_name_from_handle(uint16_t handle)
{
    static const char *names[PLUS_PLUS_LAST_IDX] = {
        "PP_SVC",
        "PP_CENTRAL_TO_SFIDA",
        "PP_CENTRAL_TO_SFIDA_VAL",
        "PP_SFIDA_COMMANDS",
        "PP_SFIDA_COMMANDS_VAL",
        "PP_SFIDA_COMMANDS_CFG",
        "PP_SFIDA_TO_CENTRAL",
        "PP_SFIDA_TO_CENTRAL_VAL",
        "PP_LED",
        "PP_LED_VAL",
        "PP_BUTTON",
        "PP_BUTTON_VAL",
        "PP_BUTTON_CFG",
        "PP_BALL_TYPE",
        "PP_BALL_TYPE_VAL",
        "PP_SLEEP_SYNC",
        "PP_SLEEP_SYNC_VAL",
    };
    for (int i = 0; i < PLUS_PLUS_LAST_IDX; i++) {
        if (plus_plus_handle_table[i] == handle) {
            return names[i];
        }
    }
    return "PP_UNKNOWN";
}

esp_gatt_status_t pgp_pp_send_cert_read(esp_gatt_if_t gatts_if,
                                        pgp_pp_conn_state_t *conn,
                                        esp_ble_gatts_cb_param_t *param)
{
    if (conn == NULL || param == NULL) {
        return ESP_GATT_AUTH_FAIL;
    }
    if (param->read.offset > conn->cert_tx_len) {
        if (param->read.need_rsp) {
            esp_ble_gatts_send_response(gatts_if, param->read.conn_id,
                                        param->read.trans_id, ESP_GATT_INVALID_OFFSET, NULL);
        }
        return ESP_GATT_INVALID_OFFSET;
    }

    esp_gatt_rsp_t rsp;
    memset(&rsp, 0, sizeof(rsp));
    rsp.attr_value.handle = param->read.handle;
    rsp.attr_value.offset = param->read.offset;

    uint16_t remaining = (uint16_t)(conn->cert_tx_len - param->read.offset);
    uint16_t chunk = remaining > 500 ? 500 : remaining;
    rsp.attr_value.len = chunk;
    if (chunk > 0) {
        memcpy(rsp.attr_value.value, conn->cert_tx_buf + param->read.offset, chunk);
    }

    if (param->read.need_rsp) {
        esp_err_t err = esp_ble_gatts_send_response(gatts_if, param->read.conn_id,
                                                    param->read.trans_id, ESP_GATT_OK, &rsp);
        if (err != ESP_OK) {
            ESP_LOGE(PP_TAG, "[%u] cert read rsp failed: %s",
                     (unsigned)param->read.conn_id, esp_err_to_name(err));
            return ESP_GATT_ERROR;
        }
    }
    return ESP_GATT_OK;
}

static esp_gatt_status_t pp_send_cmd_notify(esp_gatt_if_t gatts_if,
                                            uint16_t conn_id,
                                            uint8_t notify_data[4])
{
    esp_err_t err = esp_ble_gatts_send_indicate(
        gatts_if, conn_id,
        plus_plus_handle_table[IDX_CHAR_PP_SFIDA_COMMANDS_VAL],
        4, notify_data, false);
    return (err == ESP_OK) ? ESP_GATT_OK : ESP_GATT_ERROR;
}

esp_gatt_status_t pgp_pp_handle_write(esp_gatt_if_t gatts_if,
                                      uint16_t conn_id,
                                      uint16_t handle,
                                      const uint8_t *data,
                                      uint16_t len,
                                      pgp_pp_conn_state_t *conn,
                                      bool *out_handshake_done)
{
    if (conn == NULL || out_handshake_done == NULL) {
        return ESP_GATT_AUTH_FAIL;
    }
    *out_handshake_done = false;

    if (handle == plus_plus_handle_table[IDX_CHAR_PP_SFIDA_COMMANDS_CFG]) {
        if (len < 2 || data == NULL) return ESP_GATT_INVALID_ATTR_LEN;
        uint16_t cccd = (uint16_t)data[1] << 8 | data[0];
        if (cccd == 0x0001) {
            uint8_t notify_data[4] = { 0 };
            conn->notify_enabled = true;
            if (!pgp_pp_start_handshake(conn, notify_data)) {
                ESP_LOGW(PP_TAG, "[%u] PGP+ handshake start failed (no cert/key?)", (unsigned)conn_id);
                return ESP_GATT_AUTH_FAIL;
            }
            ESP_LOGI(PP_TAG, "[%u] PGP+ certificate notifications enabled", (unsigned)conn_id);
            return pp_send_cmd_notify(gatts_if, conn_id, notify_data);
        } else if (cccd == 0x0000) {
            conn->notify_enabled = false;
            return ESP_GATT_OK;
        }
        return ESP_GATT_INVALID_ATTR_LEN;
    }

    if (handle == plus_plus_handle_table[IDX_CHAR_PP_CENTRAL_TO_SFIDA_VAL]) {
        if (data == NULL || len == 0) return ESP_GATT_INVALID_ATTR_LEN;
        uint8_t notify_data[4] = { 0 };
        bool send_notify = false;
        bool done = false;
        if (!pgp_pp_process_handshake_write(conn, data, len, notify_data, &send_notify, &done)) {
            ESP_LOGW(PP_TAG, "[%u] PGP+ handshake step failed (state=%d)",
                     (unsigned)conn_id, (int)conn->state);
            return ESP_GATT_AUTH_FAIL;
        }
        esp_gatt_status_t st = ESP_GATT_OK;
        if (send_notify) {
            st = pp_send_cmd_notify(gatts_if, conn_id, notify_data);
        }
        if (st == ESP_GATT_OK && done) {
            *out_handshake_done = true;
        }
        return st;
    }

    if (handle == plus_plus_handle_table[IDX_CHAR_PP_BUTTON_CFG]) {
        if (len < 2 || data == NULL) return ESP_GATT_INVALID_ATTR_LEN;
        uint16_t cccd = (uint16_t)data[1] << 8 | data[0];
        conn->button_notify_enabled = (cccd != 0);
        return ESP_GATT_OK;
    }

    if (handle == plus_plus_handle_table[IDX_CHAR_PP_BALL_TYPE_VAL]) {
        if (len < 1 || data == NULL) return ESP_GATT_INVALID_ATTR_LEN;
        if (data[0] <= PGP_PP_BALL_ULTRA) {
            conn->active_ball = (pgp_pp_ball_type_t)data[0];
            s_ball_type = conn->active_ball;
            ESP_LOGI(PP_TAG, "[%u] PGP+ ball type -> %s",
                     (unsigned)conn_id, pgp_pp_ball_name(conn->active_ball));
            return ESP_GATT_OK;
        }
        return ESP_GATT_OUT_OF_RANGE;
    }

    if (handle == plus_plus_handle_table[IDX_CHAR_PP_SLEEP_SYNC_VAL]) {
        ESP_LOGD(PP_TAG, "[%u] PGP+ sleep sync write len=%u", (unsigned)conn_id, (unsigned)len);
        return ESP_GATT_OK;
    }

    return ESP_GATT_OK;
}

esp_gatt_status_t pgp_pp_send_button_press(esp_gatt_if_t gatts_if,
                                           uint16_t conn_id,
                                           pgp_pp_ball_type_t ball)
{
    /* TODO(PGP+_DUMP): Verify exact button/ball-throw payload bytes for
     * Poké / Great / Ultra Ball throws on your dumped GO Plus +. */
    uint8_t payload[2] = { 0x03, (uint8_t)ball };
    esp_err_t err = esp_ble_gatts_send_indicate(
        gatts_if, conn_id,
        plus_plus_handle_table[IDX_CHAR_PP_BUTTON_VAL],
        sizeof(payload), payload, false);
    return (err == ESP_OK) ? ESP_GATT_OK : ESP_GATT_ERROR;
}

#endif /* ESP_PLATFORM */
