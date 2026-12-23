/* Shared by the cfg80211 adapter, the UI snapshot and the ath12k worker.
 * Include after cfg80211 and errno definitions. No channel is modified here. */
#ifndef NW_SCAN_POLICY_H
#define NW_SCAN_POLICY_H

/* The desktop station requests 20 MHz scans in the 2.4 and 5 GHz bands.
 * The firmware's full channel list and 11d remain under ath12k control. */
static inline bool nw_scan_channel_usable(const struct ieee80211_channel *channel) {
  return (channel->band == NL80211_BAND_2GHZ || channel->band == NL80211_BAND_5GHZ) &&
         !(channel->flags & (IEEE80211_CHAN_DISABLED | IEEE80211_CHAN_NO_20MHZ));
}

static inline bool nw_scan_passive_only(const struct ieee80211_channel *channel) {
  return (channel->flags & (IEEE80211_CHAN_NO_IR | IEEE80211_CHAN_RADAR)) != 0;
}

/* WMI takes center frequencies in MHz. This summary is observational only. */
struct nw_scan_list_info { unsigned band5, ch157; };
static inline struct nw_scan_list_info nw_scan_list_info_get(const uint32_t *mhz, unsigned count) {
  struct nw_scan_list_info out = {0, 0};
  for (unsigned i = 0; mhz && i < count; ++i) {
    if (mhz[i] >= 5000 && mhz[i] < 5925) out.band5++;
    if (mhz[i] == 5785) out.ch157 = 1;
  }
  return out;
}

/* A bit records a successful list submission for this interface lifetime.
 * Do not retry radios that already accepted their list when a peer fails. */
struct nw_scan_sync {
  unsigned int radios;
  uint32_t sent;
};
static inline void nw_scan_reset(struct nw_scan_sync *state) {
  state->radios = 0;
  state->sent = 0;
}
static inline int nw_scan_sync_radios(struct nw_scan_sync *state, unsigned int radios,
                                      int (*send)(void *, unsigned int), void *context) {
  if (!radios || radios > 32) {
    nw_scan_reset(state);
    return -EINVAL;
  }
  if (state->radios != radios) {
    state->radios = radios;
    state->sent = 0;
  }
  int first_error = 0;
  for (unsigned int i = 0; i < radios; i++) {
    uint32_t bit = (uint32_t)1 << i;
    if (state->sent & bit) continue;
    int result = send(context, i);
    if (!result) state->sent |= bit;
    else if (!first_error) first_error = result;
  }
  return first_error;
}
#endif
