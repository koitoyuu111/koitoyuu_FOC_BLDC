const assert = require("node:assert/strict");
const test = require("node:test");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");

const read = file => fs.readFileSync(path.join(__dirname, "..", file), "utf8");
const hardware = file => read("4310-完整固件工程-R2/koitoyuu_FOC_4310/MDK-ARM/Hardware/" + file);
const context = { window: {} };
vm.runInNewContext(read("Koitoyuu-Scope/ui/foc4310.js"), context);
const foc = context.window.Foc4310;
const header = hardware("Moto.h");
const source = hardware("Moto.c").replace(/\/\*[^]*?\*\//g, "");

// Firmware expression → stable profile alias. Several channels are computed.
const aliases = {
  ol_f_e_hz: "ol_fe", n_cmd_rpm: "n_cmd", if_target_rpm: "if_tgt",
  "Moto_EncTheta()": "enc_th", "SMO.E_mag": "E_mag", "SMO.n_rpm": "smo_rpm",
  if_acc_rpm_s: "if_acc", State: "state", Mode: "mode", spd_target_rpm: "spd_tgt",
  "Enc_GetLpfFc()": "lpf_fc", "SMO.pll_err": "pll_err", "SMO.lock_quality": "lock_q",
  "SMO.reacq_cnt": "reacq_cnt", g_sl_align_off: "align_off", g_sl_spd_ref: "sl_spd_ref",
  g_sl_auto_dbg: "auto_dbg", VOFA_CalibResult: "calib_res", VOFA_CogState: "cog_st",
  VOFA_CogBad: "cog_bad", VOFA_CogRaw: "cog_raw", VOFA_CogAmp: "cog_amp",
  "Cog_Bin()": "cog_bin", "Cog_BinsCovered()": "cog_cov", "Cog_Raw()": "cog_tbl",
  cog_hold_iq: "hold_iq", "foc_wrap_pi(Moto_EncTheta()-wt)": "ang_diff",
  "foc_wrap_2pi(SMO.theta_e-smo_zero_off-g_sl_align_off)": "smo_th",
  "(cur_ang_src==CUR_ANG_SMO)?(SMO.n_rpm-rpm_dir):foc_wrap_pi(SMO.theta_e-smo_zero_off-g_sl_align_off-wt)": "sl_err",
  IDN_dbg_st: "idn_st", "Ls*1000.0f": "Ls_mH", IDN_dbg_i1: "idn_v1",
  IDN_dbg_i2: "idn_v2", IDN_dbg_iref: "idn_iref", IDN_dbg_lscnt: "idn_lscnt"
};

const groups = ["VF", "IF", "CUR", "SPD", "POS", "SL", "CALIB", "COG", "IDENTIFY"];
for (const [id, name] of groups.entries()) {
  test("4310 VOFA_GRP_" + name + " maps all twelve firmware slots", () => {
    const key = "VOFA_GRP_" + name;
    assert.match(header, new RegExp("#define\\s+" + key + "\\s+\\(" + id + "u\\)"));
    const branch = source.split("case " + key + ":")[1].split("break;")[0];
    const expected = [];
    for (const [, index, expression] of branch.matchAll(/ch\[(\d+)\]\s*=\s*([^;]+);/g)) {
      const field = expression.replace(/\s+|\(float\)|M0_Param\./g, "");
      expected[index] = aliases[field] || field;
    }
    const profile = { status_decode: {} };
    foc.applyGroupToProfile(profile, id);
    assert.equal(profile.operating_mode, "grp_" + id);
    assert.equal(expected.length, 12);
    assert.deepEqual(Array.from(profile.channels, ch => ch.alias), expected);
    assert.equal(profile.status_decode.isr_channel, expected.includes("cur_umag") ? expected.indexOf("cur_umag") : null);
    for (const math of profile.math_channels) {
      for (const alias of math.expression.match(/[a-zA-Z_]\w*/g)) assert.ok(expected.includes(alias), alias);
    }
    const frame = Buffer.from(foc.buildFrameHex(0x31, id).replace(/\s+/g, ""), "hex");
    assert.equal(frame.length, 7);
    assert.equal(frame.subarray(0, 3).toString("hex"), "fffe31");
    assert.equal(frame.readFloatLE(3), id);
  });
}

test("speed gains, SMO diagnostics and calibration status use firmware units and codes", () => {
  const groups = foc.GROUPS;
  assert.equal(groups.length, 9);
  assert.equal(groups[3].channels[7][2], "A/(rpm·s)");
  assert.equal(groups[5].channels[2][2], "RPM 或 rad");
  assert.equal(groups[5].channels[6][2], "V");
  assert.equal(groups[5].channels[11][2], "%");
  const results = groups[6].channels[3][8];
  for (const [, code] of hardware("Calib.h").matchAll(/#define\s+CAL_FAIL_\w+\s+\((\d+)u\)/g)) {
    assert.ok(results[code]?.label, code);
  }
});
