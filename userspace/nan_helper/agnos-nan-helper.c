/*
 * agnos-nan-helper: Socket-activated QCA nl80211 Wi-Fi Aware (NAN + NDP) helper
 * for AGNOS on Qualcomm WCN3990 / qcacld-3.0.
 */

#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <ifaddrs.h>
#include <linux/nl80211.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <netlink/attr.h>
#include <netlink/genl/ctrl.h>
#include <netlink/genl/genl.h>
#include <netlink/msg.h>
#include <netlink/netlink.h>
#include <openssl/evp.h>

#include "qca_nan_wmi.h"

#define DEFAULT_IFNAME "wlan0"
#define DEFAULT_NDI_NAME "nan_data0"
#define DEFAULT_SOCK_PATH "/run/sunnylink-p2p/nan.sock"
#define SD_LISTEN_FDS_START 3
#define MAX_CMD_LINE 2048

struct helper_state {
  struct nl_sock *cmd_sock;
  struct nl_sock *evt_sock;
  int nl80211_id;
  int wlan_ifindex;
  uint16_t next_tx_id;
  uint16_t publish_handle;
  bool nan_enabled;
  bool ndi_created;
  bool publishing;
  uint32_t active_ndp_id;
  char service_name[128];
  uint8_t pmk[NAN_PMK_LEN];
  bool has_pmk;
  char ndi_ipv6[INET6_ADDRSTRLEN];
};

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig) {
  (void)sig;
  g_stop = 1;
}

static int json_get_string(const char *json, const char *key, char *out, size_t out_sz) {
  char pattern[96];
  snprintf(pattern, sizeof(pattern), "\"%s\"", key);
  const char *p = strstr(json, pattern);
  if (!p) return -1;
  p += strlen(pattern);
  while (*p && (*p == ' ' || *p == '\t' || *p == ':')) p++;
  if (*p != '"') return -1;
  p++;
  size_t i = 0;
  while (*p && *p != '"' && i + 1 < out_sz) {
    if (*p == '\\' && *(p + 1)) p++;
    out[i++] = *p++;
  }
  out[i] = '\0';
  return (*p == '"') ? 0 : -1;
}

static int decode_b64_pmk(const char *b64, uint8_t out[NAN_PMK_LEN]) {
  size_t len = strlen(b64);
  if (len == 0 || len > 128) return -1;
  char norm[132];
  size_t j = 0;
  for (size_t i = 0; i < len && j + 1 < sizeof(norm); i++) {
    char c = b64[i];
    if (c == '-') c = '+';
    else if (c == '_') c = '/';
    norm[j++] = c;
  }
  while (j % 4 != 0 && j + 1 < sizeof(norm)) norm[j++] = '=';
  norm[j] = '\0';

  uint8_t tmp[96];
  int decoded = EVP_DecodeBlock(tmp, (const unsigned char *)norm, (int)j);
  if (decoded < NAN_PMK_LEN) return -1;
  size_t pad = 0;
  if (j >= 1 && norm[j - 1] == '=') pad++;
  if (j >= 2 && norm[j - 2] == '=') pad++;
  if ((size_t)decoded - pad != NAN_PMK_LEN) return -1;
  memcpy(out, tmp, NAN_PMK_LEN);
  return 0;
}

static int send_vendor_cmd(struct helper_state *st, uint32_t subcmd, const void *data, size_t data_len) {
  struct nl_msg *msg = nlmsg_alloc();
  if (!msg) return -ENOMEM;

  if (!genlmsg_put(msg, 0, 0, st->nl80211_id, 0, 0, NL80211_CMD_VENDOR, 0) ||
      nla_put_u32(msg, NL80211_ATTR_IFINDEX, (uint32_t)st->wlan_ifindex) ||
      nla_put_u32(msg, NL80211_ATTR_VENDOR_ID, QCA_NL80211_VENDOR_ID) ||
      nla_put_u32(msg, NL80211_ATTR_VENDOR_SUBCMD, subcmd) ||
      (data && data_len > 0 && nla_put(msg, NL80211_ATTR_VENDOR_DATA, (int)data_len, data))) {
    nlmsg_free(msg);
    return -EINVAL;
  }

  int rc = nl_send_sync(st->cmd_sock, msg);
  return rc;
}

struct probe_ctx {
  bool has_nan;
  bool has_ndp;
};

static int probe_wiphy_cb(struct nl_msg *msg, void *arg) {
  struct probe_ctx *ctx = (struct probe_ctx *)arg;
  struct genlmsghdr *gnlh = nlmsg_data(nlmsg_hdr(msg));
  struct nlattr *tb[NL80211_ATTR_MAX + 1];
  nla_parse(tb, NL80211_ATTR_MAX, genlmsg_attrdata(gnlh, 0), genlmsg_attrlen(gnlh, 0), NULL);

  if (!tb[NL80211_ATTR_VENDOR_DATA]) return NL_OK;
  struct nlattr *attr;
  int rem;
  nla_for_each_nested(attr, tb[NL80211_ATTR_VENDOR_DATA], rem) {
    if (nla_len(attr) >= (int)sizeof(struct nl80211_vendor_cmd_info)) {
      const struct nl80211_vendor_cmd_info *info = nla_data(attr);
      if (info->vendor_id == QCA_NL80211_VENDOR_ID) {
        if (info->subcmd == QCA_NL80211_VENDOR_SUBCMD_NAN) ctx->has_nan = true;
        if (info->subcmd == QCA_NL80211_VENDOR_SUBCMD_NDP) ctx->has_ndp = true;
      }
    }
  }
  return NL_OK;
}

static int dump_finish_cb(struct nl_msg *msg, void *arg) {
  (void)msg;
  *(int *)arg = 1;
  return NL_SKIP;
}

static int dump_error_cb(struct sockaddr_nl *nla, struct nlmsgerr *err, void *arg) {
  (void)nla;
  *(int *)arg = err->error ? err->error : -EIO;
  return NL_STOP;
}

static int probe_nan_support(struct helper_state *st, bool *nan_ok, bool *ndp_ok) {
  *nan_ok = false;
  *ndp_ok = false;
  st->wlan_ifindex = (int)if_nametoindex(DEFAULT_IFNAME);
  if (st->wlan_ifindex == 0) return -ENODEV;

  struct nl_msg *msg = nlmsg_alloc();
  struct nl_cb *cb = nl_cb_alloc(NL_CB_DEFAULT);
  if (!msg || !cb) {
    if (msg) nlmsg_free(msg);
    if (cb) nl_cb_put(cb);
    return -ENOMEM;
  }

  struct probe_ctx ctx = {false, false};
  int done = 0;
  if (!genlmsg_put(msg, 0, 0, st->nl80211_id, 0, NLM_F_DUMP, NL80211_CMD_GET_WIPHY, 0) ||
      nla_put_flag(msg, NL80211_ATTR_SPLIT_WIPHY_DUMP)) {
    nlmsg_free(msg);
    nl_cb_put(cb);
    return -EINVAL;
  }

  nl_cb_set(cb, NL_CB_VALID, NL_CB_CUSTOM, probe_wiphy_cb, &ctx);
  nl_cb_set(cb, NL_CB_FINISH, NL_CB_CUSTOM, dump_finish_cb, &done);
  nl_cb_err(cb, NL_CB_CUSTOM, dump_error_cb, &done);

  int rc = nl_send_auto(st->cmd_sock, msg);
  nlmsg_free(msg);
  if (rc < 0) {
    nl_cb_put(cb);
    return rc;
  }
  while (done == 0) {
    int r = nl_recvmsgs(st->cmd_sock, cb);
    if (r < 0) {
      done = r;
      break;
    }
  }
  nl_cb_put(cb);
  if (done < 0) return done;

  *nan_ok = ctx.has_nan;
  *ndp_ok = ctx.has_ndp;
  return 0;
}

static size_t append_tlv(uint8_t *buf, size_t offset, size_t cap, uint16_t type, const void *val, uint16_t len) {
  if (offset + sizeof(NanTlvHeader) + len > cap) return offset;
  NanTlvHeader hdr = {.type = type, .length = len};
  memcpy(buf + offset, &hdr, sizeof(hdr));
  offset += sizeof(hdr);
  if (len > 0 && val) {
    memcpy(buf + offset, val, len);
    offset += len;
  }
  return offset;
}

static int nan_enable(struct helper_state *st) {
  uint8_t buf[256];
  memset(buf, 0, sizeof(buf));
  NanMsgHeader *hdr = (NanMsgHeader *)buf;
  hdr->msgVersion = 1;
  hdr->msgId = NAN_MSG_ID_ENABLE_REQ;
  hdr->handle = 0xFFFF;
  hdr->transactionId = ++st->next_tx_id;

  size_t off = sizeof(NanMsgHeader);
  uint8_t master_pref = 128;
  uint8_t one = 1;
  uint16_t cluster_low = 0x0000;
  uint16_t cluster_high = 0xFFFF;
  off = append_tlv(buf, off, sizeof(buf), NAN_TLV_TYPE_24G_SUPPORT, &one, 1);
  off = append_tlv(buf, off, sizeof(buf), NAN_TLV_TYPE_5G_SUPPORT, &one, 1);
  off = append_tlv(buf, off, sizeof(buf), NAN_TLV_TYPE_SID_BEACON, &one, 1);
  off = append_tlv(buf, off, sizeof(buf), NAN_TLV_TYPE_MASTER_PREFERENCE, &master_pref, 1);
  off = append_tlv(buf, off, sizeof(buf), NAN_TLV_TYPE_CLUSTER_ID_LOW, &cluster_low, sizeof(cluster_low));
  off = append_tlv(buf, off, sizeof(buf), NAN_TLV_TYPE_CLUSTER_ID_HIGH, &cluster_high, sizeof(cluster_high));
  hdr->msgLen = (uint16_t)off;

  int rc = send_vendor_cmd(st, QCA_NL80211_VENDOR_SUBCMD_NAN, buf, off);
  if (rc == 0) st->nan_enabled = true;
  return rc;
}

static int nan_disable(struct helper_state *st) {
  if (!st->nan_enabled) return 0;
  NanSimpleReqMsg msg;
  memset(&msg, 0, sizeof(msg));
  msg.fwHeader.msgVersion = 1;
  msg.fwHeader.msgId = NAN_MSG_ID_DISABLE_REQ;
  msg.fwHeader.handle = 0xFFFF;
  msg.fwHeader.transactionId = ++st->next_tx_id;
  msg.fwHeader.msgLen = sizeof(msg);
  int rc = send_vendor_cmd(st, QCA_NL80211_VENDOR_SUBCMD_NAN, &msg, sizeof(msg));
  st->nan_enabled = false;
  return rc;
}

static int ndp_iface_cmd(struct helper_state *st, uint32_t ndp_subcmd) {
  struct nl_msg *msg = nlmsg_alloc();
  if (!msg) return -ENOMEM;

  if (!genlmsg_put(msg, 0, 0, st->nl80211_id, 0, 0, NL80211_CMD_VENDOR, 0) ||
      nla_put_u32(msg, NL80211_ATTR_IFINDEX, (uint32_t)st->wlan_ifindex) ||
      nla_put_u32(msg, NL80211_ATTR_VENDOR_ID, QCA_NL80211_VENDOR_ID) ||
      nla_put_u32(msg, NL80211_ATTR_VENDOR_SUBCMD, QCA_NL80211_VENDOR_SUBCMD_NDP)) {
    nlmsg_free(msg);
    return -EINVAL;
  }

  struct nlattr *nested = nla_nest_start(msg, NL80211_ATTR_VENDOR_DATA);
  if (!nested ||
      nla_put_u32(msg, QCA_WLAN_VENDOR_ATTR_NDP_SUBCMD, ndp_subcmd) ||
      nla_put_u16(msg, QCA_WLAN_VENDOR_ATTR_NDP_TRANSACTION_ID, ++st->next_tx_id) ||
      nla_put_string(msg, QCA_WLAN_VENDOR_ATTR_NDP_IFACE_STR, DEFAULT_NDI_NAME)) {
    nlmsg_free(msg);
    return -EINVAL;
  }
  nla_nest_end(msg, nested);
  return nl_send_sync(st->cmd_sock, msg);
}

static int bring_interface_up_and_get_ipv6(const char *ifname, char out_ipv6[INET6_ADDRSTRLEN]) {
  int fd = socket(AF_INET, SOCK_DGRAM, 0);
  if (fd < 0) return -errno;

  struct ifreq ifr;
  memset(&ifr, 0, sizeof(ifr));
  snprintf(ifr.ifr_name, IFNAMSIZ, "%s", ifname);
  if (ioctl(fd, SIOCGIFFLAGS, &ifr) == 0) {
    ifr.ifr_flags |= IFF_UP;
    ioctl(fd, SIOCSIFFLAGS, &ifr);
  }
  close(fd);

  out_ipv6[0] = '\0';
  for (int attempt = 0; attempt < 25; attempt++) {
    struct ifaddrs *ifaddr = NULL;
    if (getifaddrs(&ifaddr) == 0) {
      for (struct ifaddrs *ifa = ifaddr; ifa != NULL; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET6) continue;
        if (strcmp(ifa->ifa_name, ifname) != 0) continue;
        const struct sockaddr_in6 *sa6 = (const struct sockaddr_in6 *)ifa->ifa_addr;
        if (IN6_IS_ADDR_LINKLOCAL(&sa6->sin6_addr)) {
          inet_ntop(AF_INET6, &sa6->sin6_addr, out_ipv6, INET6_ADDRSTRLEN);
          break;
        }
      }
      freeifaddrs(ifaddr);
    }
    if (out_ipv6[0] != '\0') return 0;
    usleep(80000);
  }
  return -EAGAIN;
}

static int nan_publish_service(struct helper_state *st, const char *service_name) {
  char lowered[128];
  size_t len = strlen(service_name);
  if (len == 0 || len >= sizeof(lowered)) return -EINVAL;
  for (size_t i = 0; i < len; i++) lowered[i] = (char)tolower((unsigned char)service_name[i]);
  lowered[len] = '\0';

  uint8_t buf[256];
  memset(buf, 0, sizeof(buf));
  NanPublishServiceReqMsg *msg = (NanPublishServiceReqMsg *)buf;
  msg->fwHeader.msgVersion = 1;
  msg->fwHeader.msgId = NAN_MSG_ID_PUBLISH_SERVICE_REQ;
  msg->fwHeader.handle = 0xFFFF;
  msg->fwHeader.transactionId = ++st->next_tx_id;
  msg->params.ttl = 0;          /* Unlimited until stopped */
  msg->params.period = 1;
  msg->params.publishType = 2;  /* Both unsolicited & solicited */
  msg->params.txType = 0;       /* Broadcast */
  msg->params.matchAlg = 0;
  msg->params.connmap = 0;

  size_t off = sizeof(NanPublishServiceReqMsg);
  off = append_tlv(buf, off, sizeof(buf), NAN_TLV_TYPE_SERVICE_NAME, lowered, (uint16_t)len);
  msg->fwHeader.msgLen = (uint16_t)off;

  int rc = send_vendor_cmd(st, QCA_NL80211_VENDOR_SUBCMD_NAN, buf, off);
  if (rc == 0) {
    st->publishing = true;
    st->publish_handle = 1;
    snprintf(st->service_name, sizeof(st->service_name), "%s", service_name);
  }
  return rc;
}

static int nan_cancel_publish(struct helper_state *st) {
  if (!st->publishing) return 0;
  NanSimpleReqMsg msg;
  memset(&msg, 0, sizeof(msg));
  msg.fwHeader.msgVersion = 1;
  msg.fwHeader.msgId = NAN_MSG_ID_PUBLISH_SERVICE_CANCEL_REQ;
  msg.fwHeader.handle = st->publish_handle;
  msg.fwHeader.transactionId = ++st->next_tx_id;
  msg.fwHeader.msgLen = sizeof(msg);
  int rc = send_vendor_cmd(st, QCA_NL80211_VENDOR_SUBCMD_NAN, &msg, sizeof(msg));
  st->publishing = false;
  return rc;
}

static int ndp_send_responder_accept(struct helper_state *st, uint32_t ndp_instance_id) {
  struct nl_msg *msg = nlmsg_alloc();
  if (!msg) return -ENOMEM;

  if (!genlmsg_put(msg, 0, 0, st->nl80211_id, 0, 0, NL80211_CMD_VENDOR, 0) ||
      nla_put_u32(msg, NL80211_ATTR_IFINDEX, (uint32_t)st->wlan_ifindex) ||
      nla_put_u32(msg, NL80211_ATTR_VENDOR_ID, QCA_NL80211_VENDOR_ID) ||
      nla_put_u32(msg, NL80211_ATTR_VENDOR_SUBCMD, QCA_NL80211_VENDOR_SUBCMD_NDP)) {
    nlmsg_free(msg);
    return -EINVAL;
  }

  struct nlattr *nested = nla_nest_start(msg, NL80211_ATTR_VENDOR_DATA);
  if (!nested ||
      nla_put_u32(msg, QCA_WLAN_VENDOR_ATTR_NDP_SUBCMD, QCA_WLAN_VENDOR_ATTR_NDP_RESPONDER_REQUEST) ||
      nla_put_u16(msg, QCA_WLAN_VENDOR_ATTR_NDP_TRANSACTION_ID, ++st->next_tx_id) ||
      nla_put_string(msg, QCA_WLAN_VENDOR_ATTR_NDP_IFACE_STR, DEFAULT_NDI_NAME) ||
      nla_put_u32(msg, QCA_WLAN_VENDOR_ATTR_NDP_INSTANCE_ID, ndp_instance_id) ||
      nla_put_u32(msg, QCA_WLAN_VENDOR_ATTR_NDP_RESPONSE_CODE, QCA_WLAN_VENDOR_NDP_RESPONSE_ACCEPT)) {
    nlmsg_free(msg);
    return -EINVAL;
  }
  if (st->has_pmk) {
    nla_put_u32(msg, QCA_WLAN_VENDOR_ATTR_NDP_CONFIG_SECURITY, 1);
    nla_put_u32(msg, QCA_WLAN_VENDOR_ATTR_NDP_NCS_SK_TYPE, NAN_CIPHER_SUITE_NCS_SK_256);
    nla_put(msg, QCA_WLAN_VENDOR_ATTR_NDP_PMK, NAN_PMK_LEN, st->pmk);
    nla_put_string(msg, QCA_WLAN_VENDOR_ATTR_NDP_SERVICE_NAME, st->service_name);
  }
  nla_nest_end(msg, nested);
  return nl_send_sync(st->cmd_sock, msg);
}

static int vendor_event_cb(struct nl_msg *msg, void *arg) {
  struct helper_state *st = (struct helper_state *)arg;
  struct genlmsghdr *gnlh = nlmsg_data(nlmsg_hdr(msg));
  if (gnlh->cmd != NL80211_CMD_VENDOR) return NL_OK;

  struct nlattr *tb[NL80211_ATTR_MAX + 1];
  nla_parse(tb, NL80211_ATTR_MAX, genlmsg_attrdata(gnlh, 0), genlmsg_attrlen(gnlh, 0), NULL);
  if (!tb[NL80211_ATTR_VENDOR_ID] || !tb[NL80211_ATTR_VENDOR_SUBCMD] || !tb[NL80211_ATTR_VENDOR_DATA]) {
    return NL_OK;
  }
  if (nla_get_u32(tb[NL80211_ATTR_VENDOR_ID]) != QCA_NL80211_VENDOR_ID) {
    return NL_OK;
  }
  uint32_t vsubcmd = nla_get_u32(tb[NL80211_ATTR_VENDOR_SUBCMD]);
  if (vsubcmd == QCA_NL80211_VENDOR_SUBCMD_NAN) {
    struct nlattr *nan_attr;
    int nan_rem;
    nla_for_each_nested(nan_attr, tb[NL80211_ATTR_VENDOR_DATA], nan_rem) {
      if (nla_len(nan_attr) >= (int)sizeof(NanMsgHeader)) {
        const NanMsgHeader *nh = (const NanMsgHeader *)nla_data(nan_attr);
        fprintf(stderr, "nan event msgId=%u handle=%u tx=%u len=%u\n",
                nh->msgId, nh->handle, nh->transactionId, nh->msgLen);
        if (nh->msgId == NAN_MSG_ID_PUBLISH_SERVICE_RSP) {
          st->publish_handle = nh->handle;
        }
      }
    }
    return NL_OK;
  }
  if (vsubcmd != QCA_NL80211_VENDOR_SUBCMD_NDP) {
    return NL_OK;
  }

  struct nlattr *ndp_tb[QCA_WLAN_VENDOR_ATTR_NDP_MAX];
  nla_parse_nested(ndp_tb, QCA_WLAN_VENDOR_ATTR_NDP_MAX - 1, tb[NL80211_ATTR_VENDOR_DATA], NULL);
  if (!ndp_tb[QCA_WLAN_VENDOR_ATTR_NDP_SUBCMD]) return NL_OK;

  uint32_t subcmd = nla_get_u32(ndp_tb[QCA_WLAN_VENDOR_ATTR_NDP_SUBCMD]);
  fprintf(stderr, "ndp event subcmd=%u\n", subcmd);
  if (subcmd == QCA_WLAN_VENDOR_ATTR_NDP_DATA_REQUEST_IND &&
      ndp_tb[QCA_WLAN_VENDOR_ATTR_NDP_INSTANCE_ID] && st->publishing) {
    uint32_t ndp_id = nla_get_u32(ndp_tb[QCA_WLAN_VENDOR_ATTR_NDP_INSTANCE_ID]);
    st->active_ndp_id = ndp_id;
    int arc = ndp_send_responder_accept(st, ndp_id);
    fprintf(stderr, "ndp responder accept id=%u rc=%d\n", ndp_id, arc);
  } else if (subcmd == QCA_WLAN_VENDOR_ATTR_NDP_END_IND) {
    st->active_ndp_id = 0;
  }
  return NL_OK;
}

static void stop_all(struct helper_state *st) {
  nan_cancel_publish(st);
  if (st->ndi_created) {
    ndp_iface_cmd(st, QCA_WLAN_VENDOR_ATTR_NDP_INTERFACE_DELETE);
    st->ndi_created = false;
  }
  nan_disable(st);
  st->active_ndp_id = 0;
  st->has_pmk = false;
  st->ndi_ipv6[0] = '\0';
}

static void handle_client_line(struct helper_state *st, int client_fd, const char *line) {
  char cmd[64];
  char resp[512];

  if (json_get_string(line, "cmd", cmd, sizeof(cmd)) != 0) {
    snprintf(resp, sizeof(resp), "{\"ok\":false,\"error\":\"missing cmd\"}\n");
    (void)write(client_fd, resp, strlen(resp));
    return;
  }

  if (strcmp(cmd, "probe") == 0) {
    bool nan_ok = false, ndp_ok = false;
    int rc = probe_nan_support(st, &nan_ok, &ndp_ok);
    if (rc < 0) {
      snprintf(resp, sizeof(resp), "{\"ok\":false,\"nan_ready\":false,\"error\":\"%s\"}\n", strerror(-rc));
    } else {
      snprintf(resp, sizeof(resp),
               "{\"ok\":true,\"nan_ready\":%s,\"ndp_ready\":%s,\"ifname\":\"%s\"}\n",
               (nan_ok && ndp_ok) ? "true" : "false", ndp_ok ? "true" : "false", DEFAULT_IFNAME);
    }
  } else if (strcmp(cmd, "start_publish") == 0) {
    char service_name[128];
    char pmk_b64[128];
    if (json_get_string(line, "service_name", service_name, sizeof(service_name)) != 0) {
      snprintf(resp, sizeof(resp), "{\"ok\":false,\"error\":\"missing service_name\"}\n");
      (void)write(client_fd, resp, strlen(resp));
      return;
    }
    st->has_pmk = (json_get_string(line, "pmk_b64", pmk_b64, sizeof(pmk_b64)) == 0 &&
                   decode_b64_pmk(pmk_b64, st->pmk) == 0);
    st->wlan_ifindex = (int)if_nametoindex(DEFAULT_IFNAME);
    if (st->wlan_ifindex == 0) {
      snprintf(resp, sizeof(resp), "{\"ok\":false,\"error\":\"wlan0 not found\"}\n");
      (void)write(client_fd, resp, strlen(resp));
      return;
    }
    stop_all(st);
    int rc = nan_enable(st);
    if (rc == 0) {
      rc = ndp_iface_cmd(st, QCA_WLAN_VENDOR_ATTR_NDP_INTERFACE_CREATE);
      if (rc == 0) st->ndi_created = true;
    }
    if (rc == 0) {
      rc = bring_interface_up_and_get_ipv6(DEFAULT_NDI_NAME, st->ndi_ipv6);
    }
    if (rc == 0) {
      rc = nan_publish_service(st, service_name);
    }
    if (rc != 0) {
      stop_all(st);
      snprintf(resp, sizeof(resp), "{\"ok\":false,\"error\":\"nan start failed (%d)\"}\n", rc);
    } else {
      snprintf(resp, sizeof(resp),
               "{\"ok\":true,\"ndi\":\"%s\",\"ipv6\":\"%s\",\"publish_id\":%u}\n",
               DEFAULT_NDI_NAME, st->ndi_ipv6, st->publish_handle);
    }
  } else if (strcmp(cmd, "stop_publish") == 0) {
    stop_all(st);
    snprintf(resp, sizeof(resp), "{\"ok\":true}\n");
  } else if (strcmp(cmd, "status") == 0) {
    snprintf(resp, sizeof(resp),
             "{\"ok\":true,\"publishing\":%s,\"ndi\":\"%s\",\"ipv6\":\"%s\",\"active_ndp_id\":%u}\n",
             st->publishing ? "true" : "false",
             st->ndi_created ? DEFAULT_NDI_NAME : "",
             st->ndi_ipv6, st->active_ndp_id);
  } else {
    snprintf(resp, sizeof(resp), "{\"ok\":false,\"error\":\"unknown cmd\"}\n");
  }

  (void)write(client_fd, resp, strlen(resp));
}

static int init_nl80211(struct helper_state *st) {
  st->cmd_sock = nl_socket_alloc();
  st->evt_sock = nl_socket_alloc();
  if (!st->cmd_sock || !st->evt_sock) return -ENOMEM;

  if (genl_connect(st->cmd_sock) < 0 || genl_connect(st->evt_sock) < 0) return -EIO;
  st->nl80211_id = genl_ctrl_resolve(st->cmd_sock, "nl80211");
  if (st->nl80211_id < 0) return -ENOENT;

  int vendor_grp = genl_ctrl_resolve_grp(st->evt_sock, "nl80211", "vendor");
  if (vendor_grp >= 0) {
    nl_socket_add_membership(st->evt_sock, vendor_grp);
  }
  nl_socket_disable_seq_check(st->evt_sock);
  nl_socket_modify_cb(st->evt_sock, NL_CB_VALID, NL_CB_CUSTOM, vendor_event_cb, st);
  nl_socket_set_nonblocking(st->evt_sock);
  return 0;
}

static int open_listen_socket(bool systemd_socket, const char *path) {
  if (systemd_socket) {
    const char *fds = getenv("LISTEN_FDS");
    if (fds && atoi(fds) >= 1) return SD_LISTEN_FDS_START;
  }
  int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0) return -1;
  unlink(path);
  struct sockaddr_un addr;
  memset(&addr, 0, sizeof(addr));
  addr.sun_family = AF_UNIX;
  snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
  if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(fd, 8) < 0) {
    close(fd);
    return -1;
  }
  return fd;
}

int main(int argc, char **argv) {
  bool use_systemd = false;
  const char *sock_path = DEFAULT_SOCK_PATH;
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--systemd-socket") == 0) use_systemd = true;
    else if (strcmp(argv[i], "--socket") == 0 && i + 1 < argc) sock_path = argv[++i];
  }

  signal(SIGINT, on_signal);
  signal(SIGTERM, on_signal);
  signal(SIGPIPE, SIG_IGN);

  struct helper_state st;
  memset(&st, 0, sizeof(st));
  if (init_nl80211(&st) < 0) {
    fprintf(stderr, "agnos-nan-helper: failed to initialize nl80211\n");
    return 1;
  }

  int listen_fd = open_listen_socket(use_systemd, sock_path);
  if (listen_fd < 0) {
    fprintf(stderr, "agnos-nan-helper: failed to open control socket\n");
    return 1;
  }

  int evt_fd = nl_socket_get_fd(st.evt_sock);
  while (!g_stop) {
    struct pollfd pfds[2] = {
      {.fd = listen_fd, .events = POLLIN},
      {.fd = evt_fd, .events = POLLIN},
    };
    int rc = poll(pfds, 2, 1000);
    if (rc < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (pfds[1].revents & POLLIN) {
      nl_recvmsgs_default(st.evt_sock);
    }
    if (pfds[0].revents & POLLIN) {
      int cfd = accept(listen_fd, NULL, NULL);
      if (cfd >= 0) {
        char buf[MAX_CMD_LINE];
        ssize_t n = read(cfd, buf, sizeof(buf) - 1);
        if (n > 0) {
          buf[n] = '\0';
          handle_client_line(&st, cfd, buf);
        }
        close(cfd);
      }
    }
  }

  stop_all(&st);
  close(listen_fd);
  nl_socket_free(st.evt_sock);
  nl_socket_free(st.cmd_sock);
  return 0;
}
