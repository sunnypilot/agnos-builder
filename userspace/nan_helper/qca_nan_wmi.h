#ifndef QCA_NAN_WMI_H
#define QCA_NAN_WMI_H

#include <stdint.h>

#define QCA_NL80211_VENDOR_ID 0x001374
#define QCA_NL80211_VENDOR_SUBCMD_NAN 12
#define QCA_NL80211_VENDOR_SUBCMD_NDP 81

#define NAN_SERVICE_HASH_LEN 6
#define NAN_PMK_LEN 32
#define NAN_MAC_ADDR_LEN 6

/* WMI NAN message IDs (qcacld-3.0 / AOSP wifi_hal nan_i.h) */
#define NAN_MSG_ID_ERROR_RSP 0
#define NAN_MSG_ID_PUBLISH_SERVICE_REQ 3
#define NAN_MSG_ID_PUBLISH_SERVICE_RSP 4
#define NAN_MSG_ID_PUBLISH_SERVICE_CANCEL_REQ 5
#define NAN_MSG_ID_ENABLE_REQ 22
#define NAN_MSG_ID_ENABLE_RSP 23
#define NAN_MSG_ID_DISABLE_REQ 24

/* WMI NAN TLV types */
#define NAN_TLV_TYPE_SERVICE_NAME 0x0000
#define NAN_TLV_TYPE_CONFIG_FIRST 4096
#define NAN_TLV_TYPE_24G_SUPPORT 4096
#define NAN_TLV_TYPE_5G_SUPPORT 4102
#define NAN_TLV_TYPE_SID_BEACON 4108
#define NAN_TLV_TYPE_MASTER_PREFERENCE 4110
#define NAN_TLV_TYPE_CLUSTER_ID_LOW 4111
#define NAN_TLV_TYPE_CLUSTER_ID_HIGH 4112

/* Cipher suites (Wi-Fi Aware spec Table 111) */
#define NAN_CIPHER_SUITE_NCS_SK_128 1
#define NAN_CIPHER_SUITE_NCS_SK_256 2

/* QCA_NL80211_VENDOR_SUBCMD_NDP nested attributes (qcacld-3.0 qca_vendor.h) */
enum qca_wlan_vendor_attr_ndp {
  QCA_WLAN_VENDOR_ATTR_NDP_INVALID = 0,
  QCA_WLAN_VENDOR_ATTR_NDP_SUBCMD = 1,
  QCA_WLAN_VENDOR_ATTR_NDP_TRANSACTION_ID = 2,
  QCA_WLAN_VENDOR_ATTR_NDP_SERVICE_INSTANCE_ID = 3,
  QCA_WLAN_VENDOR_ATTR_NDP_CHANNEL = 4,
  QCA_WLAN_VENDOR_ATTR_NDP_PEER_DISCOVERY_MAC_ADDR = 5,
  QCA_WLAN_VENDOR_ATTR_NDP_IFACE_STR = 6,
  QCA_WLAN_VENDOR_ATTR_NDP_CONFIG_SECURITY = 7,
  QCA_WLAN_VENDOR_ATTR_NDP_CONFIG_QOS = 8,
  QCA_WLAN_VENDOR_ATTR_NDP_APP_INFO = 9,
  QCA_WLAN_VENDOR_ATTR_NDP_INSTANCE_ID = 10,
  QCA_WLAN_VENDOR_ATTR_NDP_INSTANCE_ID_ARRAY = 11,
  QCA_WLAN_VENDOR_ATTR_NDP_RESPONSE_CODE = 12,
  QCA_WLAN_VENDOR_ATTR_NDP_NDI_MAC_ADDR = 13,
  QCA_WLAN_VENDOR_ATTR_NDP_DRV_RESPONSE_STATUS_TYPE = 14,
  QCA_WLAN_VENDOR_ATTR_NDP_DRV_RETURN_VALUE = 15,
  QCA_WLAN_VENDOR_ATTR_NDP_CHANNEL_CONFIG = 16,
  QCA_WLAN_VENDOR_ATTR_NDP_NCS_SK_TYPE = 17,
  QCA_WLAN_VENDOR_ATTR_NDP_PMK = 18,
  QCA_WLAN_VENDOR_ATTR_NDP_SCID = 19,
  QCA_WLAN_VENDOR_ATTR_NDP_PASSPHRASE = 20,
  QCA_WLAN_VENDOR_ATTR_NDP_SERVICE_NAME = 21,
  QCA_WLAN_VENDOR_ATTR_NDP_MAX
};

enum qca_wlan_vendor_ndp_subcmd {
  QCA_WLAN_VENDOR_ATTR_NDP_INTERFACE_CREATE = 1,
  QCA_WLAN_VENDOR_ATTR_NDP_INTERFACE_DELETE = 2,
  QCA_WLAN_VENDOR_ATTR_NDP_INITIATOR_REQUEST = 3,
  QCA_WLAN_VENDOR_ATTR_NDP_INITIATOR_RESPONSE = 4,
  QCA_WLAN_VENDOR_ATTR_NDP_RESPONDER_REQUEST = 5,
  QCA_WLAN_VENDOR_ATTR_NDP_RESPONDER_RESPONSE = 6,
  QCA_WLAN_VENDOR_ATTR_NDP_END_REQUEST = 7,
  QCA_WLAN_VENDOR_ATTR_NDP_END_RESPONSE = 8,
  QCA_WLAN_VENDOR_ATTR_NDP_DATA_REQUEST_IND = 9,
  QCA_WLAN_VENDOR_ATTR_NDP_CONFIRM_IND = 10,
  QCA_WLAN_VENDOR_ATTR_NDP_END_IND = 11,
};

enum qca_wlan_vendor_ndp_response_code {
  QCA_WLAN_VENDOR_NDP_RESPONSE_ACCEPT = 0,
  QCA_WLAN_VENDOR_NDP_RESPONSE_REJECT = 1,
};

typedef struct __attribute__((packed)) {
  uint16_t msgVersion : 4;
  uint16_t msgId : 12;
  uint16_t msgLen;
  uint16_t handle;
  uint16_t transactionId;
} NanMsgHeader;

typedef struct __attribute__((packed)) {
  uint16_t type;
  uint16_t length;
} NanTlvHeader;

typedef struct __attribute__((packed)) {
  uint16_t ttl;
  uint16_t period;
  uint32_t replyIndFlag : 1;
  uint32_t publishType : 2;
  uint32_t txType : 1;
  uint32_t rssiThresholdFlag : 1;
  uint32_t otaFlag : 1;
  uint32_t matchAlg : 2;
  uint32_t count : 8;
  uint32_t connmap : 8;
  uint32_t pubTerminatedIndDisableFlag : 1;
  uint32_t pubMatchExpiredIndDisableFlag : 1;
  uint32_t followupRxIndDisableFlag : 1;
  uint32_t reserved : 5;
} NanPublishServiceReqParams;

typedef struct __attribute__((packed)) {
  NanMsgHeader fwHeader;
  NanPublishServiceReqParams params;
} NanPublishServiceReqMsg;

typedef struct __attribute__((packed)) {
  NanMsgHeader fwHeader;
} NanSimpleReqMsg;

#endif /* QCA_NAN_WMI_H */
