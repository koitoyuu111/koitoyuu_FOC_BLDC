/* FluxScope — koitoyuu 24V 4310 FOC Firmware Control & 9-Group VOFA Preset Module
 *
 * 对应固件：koitoyuu_FOC_4310 (STM32G431CBU6 + STSPIN32G4 + MT6835 + INA240A1)
 * 上行协议：VOFA+ JustFloat, 12 float 通道 + {00 00 80 7F}, 5kHz (VOFA_DIV=4)
 * 下行协议：定长 7 字节二进制帧 FF FE <cmd_id:u8> <value:f32_le>
 * 安全约定：任何切模式命令(0x03/0x04/0x07/0x08/0x09/0x63/0x66)下位机均强制失能(moto_Stop)，
 *          必须点击「使能(0x01)」才真正进入 moto_Start 输出 PWM。
 */

(function () {
  const PALETTE = [
    "#38BDF8", "#10B981", "#F59E0B", "#EF4444", "#A855F7", "#EC4899",
    "#14B8A6", "#FB923C", "#6366F1", "#84CC16", "#EAB308", "#06B6D4"
  ];

  const ENUM_STATE = {
    "0": { label: "STOP 停止/失能", color: "#71717A" },
    "1": { label: "CALIB 校准中", color: "#0EA5E9" },
    "2": { label: "START 运行中", color: "#10B981" }
  };

  const ENUM_MODE = {
    "0": { label: "IDLE 空闲", color: "#71717A" },
    "1": { label: "V/F 开环", color: "#F59E0B" },
    "2": { label: "CURRENT 电流环", color: "#38BDF8" },
    "3": { label: "SPEED 速度环", color: "#10B981" },
    "4": { label: "IDENTIFY 辨识", color: "#6366F1" },
    "5": { label: "POSITION 位置环", color: "#A855F7" },
    "8": { label: "IF 强拖", color: "#FB923C" },
    "9": { label: "SL_SPEED 无感", color: "#14B8A6" }
  };

  const ENUM_OL_STAGE = {
    "0": { label: "ALIGN 对齐", color: "#F59E0B" },
    "1": { label: "RAMP 升频", color: "#38BDF8" },
    "2": { label: "RUN 匀速", color: "#10B981" }
  };

  const ENUM_CALIB_RES = {
    "0": { label: "未标定", color: "#71717A" },
    "1": { label: "标定成功", color: "#10B981" },
    "2": { label: "标定失败", color: "#EF4444" }
  };

  const ENUM_COG_STATE = {
    "0": { label: "IDLE 空闲", color: "#71717A" },
    "1": { label: "PREP 准备", color: "#F59E0B" },
    "2": { label: "SCAN 扫描采样", color: "#38BDF8" },
    "3": { label: "POINT 逐点定位", color: "#38BDF8" },
    "4": { label: "STOP1 正转结束", color: "#F59E0B" },
    "5": { label: "STOP2 反转结束", color: "#F59E0B" },
    "6": { label: "CALC 计算齿槽表", color: "#6366F1" },
    "7": { label: "DONE 完成", color: "#10B981" },
    "8": { label: "FAIL 失败", color: "#EF4444" },
    "9": { label: "ABORT 中止", color: "#F59E0B" }
  };

  const ENUM_IDN_STATE = {
    "0": { label: "RES 电阻辨识", color: "#38BDF8" },
    "1": { label: "IND 电感辨识", color: "#F59E0B" },
    "2": { label: "ENC 编码器对齐", color: "#A855F7" },
    "3": { label: "DONE 辨识完成", color: "#10B981" },
    "4": { label: "FAIL 辨识失败", color: "#EF4444" }
  };

  const ENUM_IDN_RES = {
    "0": { label: "未辨识", color: "#71717A" },
    "10": { label: "参数辨识中", color: "#38BDF8" },
    "11": { label: "辨识成功", color: "#10B981" },
    "12": { label: "辨识中止", color: "#F59E0B" },
    "13": { label: "辨识失败", color: "#EF4444" }
  };

  // 9 个 VOFA 显示组（与 Moto.c 中 Moto_VOFA_BuildFrame() 的 switch(vofa_grp) 完全一致）
  const VOFA_GROUPS = [
    {
      id: 0,
      key: "grp_0",
      name: "组0: V/F 开环",
      shortName: "V/F开环",
      plots: [
        { id: "plot_1", title: "V/F 转速与电频率", y_label: "RPM / Hz", height_weight: 1.0 },
        { id: "plot_2", title: "相电流与 dq 轴电流 (A)", y_label: "A / V", height_weight: 1.0 }
      ],
      channels: [
        ["目标电频率", "ol_fe", "Hz", true, "plot_1", true, 2],
        ["设定转速", "n_cmd", "RPM", true, "plot_1", true, 1],
        ["实测转速", "rpm_dir", "RPM", true, "plot_1", true, 1],
        ["开环电角度", "wt", "rad", false, "none", false, 3],
        ["A相电流Ia", "Ia", "A", false, "plot_2", false, 3],
        ["B相电流Ib", "Ib", "A", false, "plot_2", false, 3],
        ["C相电流Ic", "Ic", "A", false, "plot_2", false, 3],
        ["d轴电流Id", "Id", "A", true, "plot_2", true, 3],
        ["q轴电流Iq", "Iq", "A", true, "plot_2", true, 3],
        ["V/F输出Uq", "Uq", "V", false, "plot_2", false, 2],
        ["电压矢量|U|", "cur_umag", "V", true, "plot_2", true, 2],
        ["开环阶段", "ol_stage", "", false, "none", true, 0, "enum", ENUM_OL_STAGE]
      ],
      math: [
        { id: "M0", name: "电压调制比(24V)", alias: "mod_idx", expression: "cur_umag / 13.8564", unit: "ratio", color: "#EC4899", plot_id: "plot_2", visible: false, show_card: true, decimals: 3 }
      ],
      stateCh: 11,
      stateEnum: ENUM_OL_STAGE,
      umagCh: 10
    },
    {
      id: 1,
      key: "grp_1",
      name: "组1: I/F 强拖",
      shortName: "I/F强拖",
      plots: [
        { id: "plot_1", title: "I/F 转速与 SMO 观测转速 (RPM)", y_label: "RPM", height_weight: 1.1 },
        { id: "plot_2", title: "dq 电流与反电势 E_mag", y_label: "A / V", height_weight: 0.9 }
      ],
      channels: [
        ["I/F目标转速", "if_tgt", "RPM", true, "plot_1", true, 1],
        ["编码器实测转速", "rpm_dir", "RPM", true, "plot_1", true, 1],
        ["I/F Iq指令", "if_iq", "A", true, "plot_2", true, 3],
        ["Iq实测", "Iq", "A", true, "plot_2", true, 3],
        ["Id实测", "Id", "A", true, "plot_2", false, 3],
        ["开环电角度wt", "wt", "rad", false, "none", false, 3],
        ["编码器电角度", "enc_th", "rad", false, "none", false, 3],
        ["SMO反电势E_mag", "E_mag", "V", true, "plot_2", true, 3],
        ["SMO观测转速", "smo_rpm", "RPM", true, "plot_1", true, 1],
        ["电压矢量|U|", "cur_umag", "V", false, "plot_2", true, 2],
        ["I/F升频斜率", "if_acc", "rpm/s", false, "none", false, 1],
        ["电机状态State", "state", "", false, "none", true, 0, "enum", ENUM_STATE]
      ],
      math: [],
      stateCh: 11,
      stateEnum: ENUM_STATE,
      umagCh: 9
    },
    {
      id: 2,
      key: "grp_2",
      name: "组2: 电流环整定",
      shortName: "电流环",
      plots: [
        { id: "plot_1", title: "dq 轴电流跟踪 (A)", y_label: "A", height_weight: 1.15 },
        { id: "plot_2", title: "dq 轴输出电压与 |U| (V)", y_label: "V", height_weight: 0.85 }
      ],
      channels: [
        ["Id实测", "Id", "A", true, "plot_1", true, 3],
        ["Iq实测", "Iq", "A", true, "plot_1", true, 3],
        ["Id目标", "Id_tgt", "A", true, "plot_1", true, 3],
        ["Iq目标", "Iq_tgt", "A", true, "plot_1", true, 3],
        ["Ud输出", "Ud", "V", true, "plot_2", false, 3],
        ["Uq输出", "Uq", "V", true, "plot_2", false, 3],
        ["电压矢量|U|", "cur_umag", "V", true, "plot_2", true, 3],
        ["电流环Kp", "cur_kp", "V/A", false, "none", false, 3],
        ["电流环Ki", "cur_ki", "V/A", false, "none", false, 4],
        ["A相电流Ia", "Ia", "A", false, "plot_1", false, 3],
        ["B相电流Ib", "Ib", "A", false, "plot_1", false, 3],
        ["C相电流Ic", "Ic", "A", false, "plot_1", false, 3]
      ],
      math: [
        { id: "M0", name: "Iq跟踪误差", alias: "iq_err", expression: "Iq_tgt - Iq", unit: "A", color: "#EC4899", plot_id: "plot_1", visible: false, show_card: true, decimals: 3 },
        { id: "M1", name: "电压调制比(24V)", alias: "mod_idx", expression: "cur_umag / 13.8564", unit: "ratio", color: "#14B8A6", plot_id: "plot_2", visible: false, show_card: true, decimals: 3 }
      ],
      stateCh: null,
      umagCh: 6
    },
    {
      id: 3,
      key: "grp_3",
      name: "组3: 速度环整定",
      shortName: "速度环",
      plots: [
        { id: "plot_1", title: "速度环响应 (RPM)", y_label: "RPM", height_weight: 1.15 },
        { id: "plot_2", title: "q轴电流与电压矢量 (A / V)", y_label: "A / V", height_weight: 0.85 }
      ],
      channels: [
        ["目标转速", "spd_tgt", "RPM", true, "plot_1", true, 1],
        ["实测转速", "rpm_dir", "RPM", true, "plot_1", true, 1],
        ["实际给定转速", "spd_ref", "RPM", true, "plot_1", false, 1],
        ["Iq目标", "Iq_tgt", "A", true, "plot_2", true, 3],
        ["Iq实测", "Iq", "A", true, "plot_2", true, 3],
        ["速度环积分", "spd_integ", "A", false, "none", false, 3],
        ["速度环Kp", "spd_kp", "A/rpm", false, "none", false, 4],
        ["速度环Ki", "spd_ki", "A/(rpm·s)", false, "none", false, 4],
        ["电压矢量|U|", "cur_umag", "V", true, "plot_2", true, 2],
        ["Iq限幅", "spd_iq_max", "A", false, "none", false, 2],
        ["速度外环使能", "spd_en", "", false, "none", false, 0],
        ["转速低通fc", "lpf_fc", "Hz", false, "none", false, 1]
      ],
      math: [
        { id: "M0", name: "电压调制比(24V)", alias: "mod_idx", expression: "cur_umag / 13.8564", unit: "ratio", color: "#EC4899", plot_id: "plot_2", visible: false, show_card: true, decimals: 3 },
        { id: "M1", name: "转速跟踪误差", alias: "spd_err", expression: "spd_tgt - rpm_dir", unit: "RPM", color: "#14B8A6", plot_id: "plot_1", visible: false, show_card: true, decimals: 1 }
      ],
      stateCh: null,
      umagCh: 8
    },
    {
      id: 4,
      key: "grp_4",
      name: "组4: 位置环整定",
      shortName: "位置环",
      plots: [
        { id: "plot_1", title: "机械位置跟踪 (rad)", y_label: "rad", height_weight: 1.15 },
        { id: "plot_2", title: "位置误差 · 转速与 Iq", y_label: "rad / RPM / A", height_weight: 0.85 }
      ],
      channels: [
        ["目标机械角", "pos_tgt", "rad", true, "plot_1", true, 3],
        ["斜坡目标角", "pos_ref", "rad", true, "plot_1", false, 3],
        ["实测机械角", "th_enc", "rad", true, "plot_1", true, 3],
        ["位置误差", "pos_err", "rad", true, "plot_2", true, 4],
        ["速度环给定", "spd_ref", "RPM", false, "plot_2", false, 1],
        ["实测转速", "rpm_dir", "RPM", true, "plot_2", true, 1],
        ["Iq实测", "Iq", "A", true, "plot_2", true, 3],
        ["电压矢量|U|", "cur_umag", "V", false, "none", true, 2],
        ["位置环Kp", "pos_kp", "rpm/rad", false, "none", false, 1],
        ["位置环限速", "pos_vmax", "RPM", false, "none", false, 1],
        ["工作模式Mode", "mode", "", false, "none", true, 0, "enum", ENUM_MODE],
        ["电机状态State", "state", "", false, "none", true, 0, "enum", ENUM_STATE]
      ],
      math: [],
      stateCh: 11,
      stateEnum: ENUM_STATE,
      umagCh: 7
    },
    {
      id: 5,
      key: "grp_5",
      name: "组5: 无感 SMO",
      shortName: "无感SMO",
      plots: [
        { id: "plot_1", title: "SMO 观测转速 vs 编码器转速 (RPM)", y_label: "RPM", height_weight: 1.1 },
        { id: "plot_2", title: "SMO 反电势、跟踪误差与锁定质量", y_label: "V / rad / RPM", height_weight: 0.9 }
      ],
      channels: [
        ["SMO对齐电角度", "smo_th", "rad", false, "none", false, 3],
        ["Park实际电角度", "wt", "rad", false, "none", false, 3],
        ["SMO闭环转速差 / 其余角差", "sl_err", "RPM 或 rad", true, "plot_2", true, 3],
        ["SMO观测转速", "smo_rpm", "RPM", true, "plot_1", true, 1],
        ["编码器实测转速", "rpm_dir", "RPM", true, "plot_1", true, 1],
        ["反电势幅值E_mag", "E_mag", "V", true, "plot_2", true, 3],
        ["PLL鉴相误差电压", "pll_err", "V", true, "plot_2", true, 3],
        ["锁定误差（越低越好）", "lock_q", "", true, "plot_2", true, 3],
        ["重捕获计数", "reacq_cnt", "cnt", false, "none", true, 0],
        ["切换相位对齐量", "align_off", "rad", false, "none", false, 3],
        ["无感速度斜坡", "sl_spd_ref", "RPM", true, "plot_1", false, 1],
        ["切换条件满足率（-1关闭）", "auto_dbg", "%", false, "none", true, 1]
      ],
      math: [],
      stateCh: null,
      umagCh: null
    },
    {
      id: 6,
      key: "grp_6",
      name: "组6: 零点校准",
      shortName: "零点校准",
      plots: [
        { id: "plot_1", title: "电角度与标定角差 (rad)", y_label: "rad", height_weight: 1.0 },
        { id: "plot_2", title: "标定电流 Id / Iq (A)", y_label: "A", height_weight: 1.0 }
      ],
      channels: [
        ["电角度零点", "theta_off", "rad", false, "none", true, 4],
        ["编码器方向", "enc_dir", "", false, "none", true, 0],
        ["Flash校准有效", "calib_ok", "", false, "none", true, 0],
        // 多个功能共用 VOFA_CalibResult，11~13 的含义取决于操作。
        ["操作结果/进度", "calib_res", "", false, "none", true, 0, "enum", {
          ...ENUM_CALIB_RES,
          1: { label: "操作成功", color: "#10B981" },
          2: { label: "操作失败", color: "#EF4444" },
          3: { label: "缺少校准数据", color: "#EF4444" },
          4: { label: "电流零点或编码器未就绪", color: "#EF4444" },
          5: { label: "当前状态不允许操作", color: "#F59E0B" },
          10: { label: "参数辨识中", color: "#38BDF8" },
          11: { label: "等待停稳 / 辨识成功", color: "#38BDF8" },
          12: { label: "正转对齐 / 辨识中止", color: "#38BDF8" },
          13: { label: "正转采样 / 辨识失败", color: "#38BDF8" },
          14: { label: "反转前停稳", color: "#38BDF8" },
          15: { label: "反转对齐", color: "#38BDF8" },
          16: { label: "反转采样", color: "#38BDF8" },
          17: { label: "采样结束停机", color: "#38BDF8" },
          18: { label: "保存至 Flash", color: "#38BDF8" },
          20: { label: "校准失败，原因未知", color: "#EF4444" },
          21: { label: "校准采样点不足", color: "#EF4444" },
          22: { label: "校准数据异常", color: "#EF4444" },
          23: { label: "Flash 写入失败", color: "#EF4444" },
          24: { label: "校准中止", color: "#F59E0B" },
          30: { label: "已切入 SMO 闭环", color: "#10B981" },
          31: { label: "切入 SMO 失败", color: "#EF4444" },
          33: { label: "失锁，反电势过低", color: "#EF4444" },
          34: { label: "失锁，转速差过大", color: "#EF4444" },
          35: { label: "失锁，反电势及转速异常", color: "#EF4444" },
          36: { label: "失锁，频繁重捕获", color: "#EF4444" },
          37: { label: "失锁，反电势低且频繁重捕获", color: "#EF4444" },
          38: { label: "失锁，转速差大且频繁重捕获", color: "#EF4444" },
          39: { label: "自动退回 I/F 或失锁多项异常", color: "#F59E0B" }
        }],
        ["实测机械角", "th_enc", "rad", true, "plot_1", false, 3],
        ["命令电角度wt", "wt", "rad", true, "plot_1", false, 3],
        ["角差(Enc-wt)", "ang_diff", "rad", true, "plot_1", true, 4],
        ["d轴电流Id", "Id", "A", true, "plot_2", true, 3],
        ["q轴电流Iq", "Iq", "A", true, "plot_2", true, 3],
        ["电流环Kp", "cur_kp", "V/A", false, "none", false, 3],
        ["工作模式Mode", "mode", "", false, "none", true, 0, "enum", ENUM_MODE],
        ["电机状态State", "state", "", false, "none", true, 0, "enum", ENUM_STATE]
      ],
      math: [],
      stateCh: 11,
      stateEnum: ENUM_STATE,
      umagCh: null
    },
    {
      id: 7,
      key: "grp_7",
      name: "组7: 齿槽标定",
      shortName: "齿槽标定",
      plots: [
        { id: "plot_1", title: "齿槽补偿电流与实测 Iq (A)", y_label: "A", height_weight: 1.05 },
        { id: "plot_2", title: "当前 Bin 与位置误差", y_label: "bin / rad", height_weight: 0.95 }
      ],
      channels: [
        ["齿槽状态机", "cog_st", "", false, "none", true, 0, "enum", ENUM_COG_STATE],
        ["作废Bin数", "cog_bad", "cnt", false, "none", true, 0],
        ["标定实时保持Iq", "cog_raw", "A", true, "plot_1", true, 3],
        ["补偿峰值Amp", "cog_amp", "A", false, "none", true, 3],
        ["实时补偿量", "cog_comp", "A", true, "plot_1", true, 3],
        ["当前Bin号", "cog_bin", "bin", true, "plot_2", true, 0],
        ["已覆盖Bin数", "cog_cov", "bin", false, "none", true, 0],
        ["当前表项Raw", "cog_tbl", "", false, "none", false, 0],
        ["位置保持误差", "pos_err", "rad", true, "plot_2", true, 4],
        ["实测转速", "rpm_dir", "RPM", false, "none", true, 1],
        ["Iq实测", "Iq", "A", true, "plot_1", true, 3],
        ["标定Iq垫底", "hold_iq", "A", false, "none", false, 3]
      ],
      math: [],
      stateCh: 0,
      stateEnum: ENUM_COG_STATE,
      umagCh: null
    },
    {
      id: 8,
      key: "grp_8",
      name: "组8: 参数辨识",
      shortName: "参数辨识",
      plots: [
        { id: "plot_1", title: "d/q 轴电流与稳态基准 (A)", y_label: "A", height_weight: 1.05 },
        { id: "plot_2", title: "激励电压与辨识结果 (V / Ω / mH)", y_label: "V / Ω / mH", height_weight: 0.95 }
      ],
      channels: [
        ["辨识阶段", "idn_st", "", false, "none", true, 0, "enum", ENUM_IDN_STATE],
        ["辨识结果码", "calib_res", "", false, "none", true, 0, "enum", ENUM_IDN_RES],
        ["d轴电流Id", "Id", "A", true, "plot_1", true, 3],
        ["q轴电流Iq", "Iq", "A", true, "plot_1", true, 3],
        ["d轴激励Ud", "Ud", "V", true, "plot_2", true, 3],
        ["q轴激励Uq", "Uq", "V", true, "plot_2", false, 3],
        ["相电阻Rs", "Rs", "Ω", true, "plot_2", true, 3],
        ["相电感Ls", "Ls_mH", "mH", true, "plot_2", true, 3],
        ["工作点电压V1", "idn_v1", "V", false, "none", false, 3],
        ["工作点电压V2", "idn_v2", "V", false, "none", false, 3],
        ["稳态基准i_ref", "idn_iref", "A", true, "plot_1", true, 3],
        ["电感采样计数", "idn_lscnt", "cnt", false, "none", true, 0]
      ],
      math: [],
      stateCh: 0,
      stateEnum: ENUM_IDN_STATE,
      umagCh: null
    }
  ];

  // 手动命令列表。0x6E / 0x6F 使用带查询号的接收流程。
  const CMD_CATALOG = [
    { id: 0x01, symbol: "CMD_START", name: "启动/使能 (START)", defVal: 0 },
    { id: 0x02, symbol: "CMD_STOP", name: "停止/失能 (STOP)", defVal: 0 },
    { id: 0x03, symbol: "CMD_IDLE", name: "切空闲模式并解除急停软件锁", defVal: 0 },
    { id: 0x04, symbol: "CMD_OPENLOOP", name: "切 V/F 开环模式", defVal: 0 },
    { id: 0x05, symbol: "CMD_CALIB", name: "电流零点校准", defVal: 0 },
    { id: 0x06, symbol: "CMD_OL_RESET", name: "复位开环流程", defVal: 0 },
    { id: 0x07, symbol: "CMD_CURRENT", name: "切电流环模式", defVal: 0 },
    { id: 0x08, symbol: "CMD_SPD_MODE", name: "切速度环模式", defVal: 0 },
    { id: 0x09, symbol: "CMD_POS_MODE", name: "切位置环模式", defVal: 0 },
    { id: 0x10, symbol: "CMD_OL_FREQ", name: "开环电频率 Hz", defVal: 10 },
    { id: 0x11, symbol: "CMD_OL_ACCEL", name: "开环升频斜率 Hz/s", defVal: 5 },
    { id: 0x12, symbol: "CMD_OL_ALIGN_I", name: "开环对齐电流 A", defVal: 0.3 },
    { id: 0x13, symbol: "CMD_OL_BOOST_V", name: "V/F 低频补偿电压 V", defVal: 0.8 },
    { id: 0x14, symbol: "CMD_OL_KVF", name: "V/F 斜率 V/Hz", defVal: 0.05 },
    { id: 0x15, symbol: "CMD_OL_RPM", name: "目标转速 RPM (V/F/速度/无感)", defVal: 200 },
    { id: 0x20, symbol: "CMD_ID_TGT", name: "Id 目标电流 A (±1.5)", defVal: 0 },
    { id: 0x21, symbol: "CMD_IQ_TGT", name: "Iq 目标电流 A (±1.5)", defVal: 0.2 },
    { id: 0x30, symbol: "CMD_ENC_EN", name: "编码器使能 (0/1)", defVal: 1 },
    { id: 0x31, symbol: "CMD_VOFA_GRP", name: "VOFA 显示组 (0~8)", defVal: 3 },
    { id: 0x32, symbol: "CMD_SPD_EN", name: "速度外环开关 (0/1)", defVal: 1 },
    { id: 0x33, symbol: "CMD_ENC_WIN", name: "转速低通截止 fc Hz", defVal: 280 },
    { id: 0x34, symbol: "CMD_ANG_KP", name: "角度环 Kp (rpm/rad)", defVal: 100 },
    { id: 0x35, symbol: "CMD_ANG_TH", name: "角度环启用阈值 rpm", defVal: 5 },
    { id: 0x36, symbol: "CMD_ANG_LIM", name: "角度环限幅 rpm", defVal: 20 },
    { id: 0x37, symbol: "CMD_COG_EN", name: "齿槽前馈开关 (0/1)", defVal: 1 },
    { id: 0x38, symbol: "CMD_COG_CAL", name: "一键测齿槽表", defVal: 1 },
    { id: 0x39, symbol: "CMD_COG_ERASE", name: "擦除齿槽表", defVal: 1 },
    { id: 0x40, symbol: "CMD_CUR_KP", name: "电流环 Kp (V/A)", defVal: 10.45522 },
    { id: 0x41, symbol: "CMD_CUR_KI", name: "电流环 Ki (V/A)", defVal: 1.3144424 },
    { id: 0x42, symbol: "CMD_CUR_ANG", name: "角度源 (0=开环 1=编码器)", defVal: 1 },
    { id: 0x43, symbol: "CMD_CUR_RESET", name: "清电流环积分", defVal: 0 },
    { id: 0x44, symbol: "CMD_CUR_BW", name: "电流环带宽 fc Hz", defVal: 800 },
    { id: 0x46, symbol: "CMD_SPD_KP", name: "速度环 Kp (A/rpm)", defVal: 0.003 },
    { id: 0x47, symbol: "CMD_SPD_KI", name: "速度环 Ki (A/(rpm·s))", defVal: 0.16 },
    { id: 0x50, symbol: "CMD_CALIB_SAVE", name: "校准参数存 Flash", defVal: 1 },
    { id: 0x51, symbol: "CMD_CALIB_ERASE", name: "擦除 Flash 校准", defVal: 1 },
    { id: 0x54, symbol: "CMD_CALIB_AUTO", name: "一键全自动零点标定", defVal: 1 },
    { id: 0x56, symbol: "CMD_SET_THETA_OFF", name: "手动设电角度零点 rad", defVal: 0 },
    { id: 0x57, symbol: "CMD_POS_TGT", name: "位置目标机械角 rad", defVal: 0 },
    { id: 0x58, symbol: "CMD_POS_EN", name: "模式选择 (0 速度 / 1 位置)", defVal: 1 },
    { id: 0x59, symbol: "CMD_POS_KP", name: "位置环 Kp (rpm/rad)", defVal: 80 },
    { id: 0x5A, symbol: "CMD_POS_VMAX", name: "位置环限速 Vmax rpm", defVal: 300 },
    { id: 0x5B, symbol: "CMD_SMO_EN", name: "SMO 观测器开关 (0/1)", defVal: 1 },
    { id: 0x5C, symbol: "CMD_SMO_ZERO", name: "SMO 零偏校准", defVal: 1 },
    { id: 0x5D, symbol: "CMD_IDENTIFY", name: "Rs/Ls 在线辨识", defVal: 1 },
    { id: 0x5E, symbol: "CMD_SET_DC", name: "母线电压 Vdc V", defVal: 24 },
    { id: 0x5F, symbol: "CMD_ENC_DIR", name: "编码器方向 (±1 / 0 翻转 / 2 自动)", defVal: 1 },
    { id: 0x60, symbol: "CMD_STSPIN_STAT", name: "查询 STSPIN32G4 故障状态", defVal: 0 },
    { id: 0x62, symbol: "CMD_DIAG_QUERY", name: "读取启动明细", defVal: 1 },
    { id: 0x61, symbol: "CMD_CLEAR_FAULT", name: "停机后清驱动故障 (1)", defVal: 1 },
    { id: 0x63, symbol: "CMD_IF_START", name: "切 I/F 强拖模式", defVal: 0 },
    { id: 0x64, symbol: "CMD_IF_RPM", name: "I/F 目标转速 rpm", defVal: 300 },
    { id: 0x65, symbol: "CMD_IF_STOP", name: "退出 I/F 强拖", defVal: 0 },
    { id: 0x66, symbol: "CMD_SL_SPEED", name: "切无感速度环模式", defVal: 0 },
    { id: 0x67, symbol: "CMD_SL_CLOSE", name: "手动切入 SMO 闭环", defVal: 1 },
    { id: 0x68, symbol: "CMD_IF_IQ", name: "I/F q轴电流 A", defVal: 0.45 },
    { id: 0x69, symbol: "CMD_IF_ACC", name: "I/F 升频斜率 rpm/s", defVal: 20 },
    { id: 0x6A, symbol: "CMD_PLL_KP", name: "SMO PLL Kp", defVal: 120 },
    { id: 0x6B, symbol: "CMD_PLL_KI", name: "SMO PLL Ki", defVal: 3600 },
    { id: 0x6C, symbol: "CMD_SL_AUTO", name: "无感自动切换开关 (0/1)", defVal: 1 },
    { id: 0x6D, symbol: "CMD_VOFA_LINK", name: "上行链路（R2 仅 USB）", defVal: 1 },
    { id: 0x6E, symbol: "CMD_STATUS_QUERY", name: "查询模式及运行状态", defVal: 1 },
    { id: 0x6F, symbol: "CMD_HW_QUERY", name: "读取启动与外设诊断", defVal: 1 },
    { id: 0x75, symbol: "CMD_DRIVER_REINIT", name: "停机重新初始化", defVal: 1 },
    { id: 0xFF, symbol: "CMD_EMERGENCY", name: "紧急急停 (E-STOP)", defVal: 0 }
  ];

  // 模式按钮 → 对应命令与推荐 VOFA 组
  const MODE_MAP = {
    idle: { cmd: 0x03, label: "IDLE 空闲", grp: null },
    vf: { cmd: 0x04, label: "V/F 开环", grp: 0 },
    if_mode: { cmd: 0x63, label: "I/F 强拖", grp: 1 },
    current: { cmd: 0x07, label: "电流环", grp: 2 },
    speed: { cmd: 0x08, label: "速度环", grp: 3 },
    position: { cmd: 0x09, label: "位置环", grp: 4 },
    sensorless: { cmd: 0x66, label: "无感速度环", grp: 5 }
  };

  function buildFrameHex(cmdId, value) {
    const buf = new ArrayBuffer(7);
    const dv = new DataView(buf);
    dv.setUint8(0, 0xFF);
    dv.setUint8(1, 0xFE);
    dv.setUint8(2, cmdId & 0xFF);
    dv.setFloat32(3, Number(value) || 0, true);
    const bytes = new Uint8Array(buf);
    return Array.from(bytes)
      .map((b) => b.toString(16).toUpperCase().padStart(2, "0"))
      .join(" ");
  }

  function applyGroupToProfile(profile, grpIdx) {
    const grp = VOFA_GROUPS[grpIdx] || VOFA_GROUPS[3];
    profile.operating_mode = grp.key;
    profile.profile_name = (grp.local?"":"koitoyuu_4310_")+grp.shortName;
    profile.plots = grp.plots.map((p) => ({ ...p }));

    profile.channels = grp.channels.map((spec, idx) => {
      const [name, alias, unit, visible, plot_id, show_card, decimals, decType, enumMap] = spec;
      return {
        index: idx,
        name,
        alias,
        unit,
        color: PALETTE[idx % PALETTE.length],
        width: 1.5,
        display_gain: 1.0,
        visible: !!visible,
        plot_id,
        show_card: !!show_card,
        decimals: decimals ?? 2,
        decoder_type: decType || "float",
        enum_map: enumMap ? JSON.parse(JSON.stringify(enumMap)) : {},
        bitmask_map: {}
      };
    });

    profile.math_channels = (grp.math || []).map((m) => ({
      id: m.id,
      name: m.name,
      alias: m.alias,
      expression: m.expression,
      unit: m.unit,
      color: m.color,
      width: 1.5,
      visible: !!m.visible,
      plot_id: m.plot_id,
      show_card: !!m.show_card,
      decimals: m.decimals ?? 3
    }));

    if (profile.status_decode) {
      profile.status_decode.initialized = true;
      profile.status_decode.fault_enabled = false;
      profile.status_decode.fault_channel = null;
      if (grp.stateCh !== null && grp.stateCh !== undefined) {
        profile.status_decode.state_enabled = true;
        profile.status_decode.state_channel = grp.stateCh;
        profile.status_decode.state_enum_map = JSON.parse(JSON.stringify(grp.stateEnum || ENUM_STATE));
      } else {
        profile.status_decode.state_enabled = false;
        profile.status_decode.state_channel = null;
      }
      if (grp.umagCh !== null && grp.umagCh !== undefined) {
        profile.status_decode.isr_enabled = true;
        profile.status_decode.isr_channel = grp.umagCh;
        profile.status_decode.isr_label = "电压矢量|U| (上限13.86V)";
        profile.status_decode.isr_full_scale = 13.86;
        profile.status_decode.isr_unit = "V";
      } else {
        profile.status_decode.isr_enabled = false;
        profile.status_decode.isr_channel = null;
      }
    }

    // 同步更新右侧栏数字网格卡片与状态徽章（保留用户自定义控件，仅刷新默认控件绑定）
    if (Array.isArray(profile.drawer_widgets)) {
      const cards = [];
      profile.channels.forEach((ch) => {
        if (ch.show_card && ch.decoder_type === "float") {
          cards.push({ ch: `CH${ch.index}`, dec: ch.decimals, sub: "none", rules: [] });
        }
      });
      profile.math_channels.forEach((mc) => {
        if (mc.show_card) {
          cards.push({ ch: mc.id, dec: mc.decimals, sub: "none", rules: [] });
        }
      });
      profile.drawer_widgets.forEach((w) => {
        if (w.id === "w_num_1" && w.type === "num_grid") {
          w.cards = cards;
        } else if (w.id === "w_enum_1" && w.type === "enum_badge") {
          if (grp.stateCh !== null && grp.stateCh !== undefined) {
            w.enabled = true;
            w.channel = `CH${grp.stateCh}`;
            w.enumMap = Object.entries(grp.stateEnum || ENUM_STATE).map(([k, v]) => ({
              k,
              label: v.label,
              color: v.color
            }));
          } else {
            w.enabled = false;
          }
        } else if (w.id === "w_bar_1" && w.type === "linear_bar") {
          if (grp.umagCh !== null && grp.umagCh !== undefined) {
            w.enabled = true;
            w.title = "电压矢量 |U| (24V上限13.86V)";
            w.channel = `CH${grp.umagCh}`;
            w.min = 0;
            w.max = 13.86;
            w.decimals = 2;
            w.unitOverride = "V";
          } else {
            w.enabled = false;
          }
        }
      });
    }

    return grp;
  }

  function createController(deps) {
    const { invoke, showToast, getProfile, onProfileChanged } = deps;
    const txHistory = [];
    const modeKeys = ["idle", "vf", "current", "speed", null, "position", null, null, "if_mode", "sensorless"];
    const stateNames = ["停止", "校准中", "运行中"];
    let epoch = null;
    let token = Math.floor(Math.random() * 999999);
    let expected = null;
    let request = 0;
    let pollTimer, expiryTimer;
    let detail = false, previousSample = null;
    let snapshot = {message:"连接 JustFloat 串口后读取硬件", rows:[]};
    function publish(value) {
      snapshot = value;
      deps.onHardware?.(value);
    }
    function queryHardware() {
      resetStatus("正在读取启动状态");
      if (epoch === null) {
        resetStatus("需连接 JustFloat 串口");
        return;
      }
      detail = true;
      armExpiry();
      queryStatus();
    }
    function hardwareReport(reply,label) {
      const [,mode,state,flags,step,driver,power,status,reason,group,count,ms,bus] = reply;
      const has = bit => !!(flags & (1 << bit));
      let freq = "读取中";
      if (previousSample) {
        const dt = (ms - previousSample.ms) >>> 0;
        if (dt && dt < 4000) freq = (((count - previousSample.count) >>> 0) / dt).toFixed(2)+" kHz";
      }
      previousSample = {ms,count};
      const stages = ["完成","驱动配置","ADC1 校准","ADC2 校准","TIM1 通道","ADC2 启动","ADC1 启动","TIM1 输出","等待采样超时","电流零偏"];
      const errors = ["正常","I²C 无应答","解锁失败","供电档位","清锁存失败","上锁失败","寄存器校验","驱动未就绪"];
      const stops = ["无","停止指令","急停指令","Flash 操作","模式切换","标定","电流校零","状态保护","编码器失效","零偏无效","初始化失败"];
      const hex = x=>"0x"+x.toString(16).padStart(2,"0").toUpperCase();
      const mismatch = getProfile().operating_mode !== "grp_"+group;
      const message = has(12) ? "急停已锁存 · 排除故障后手动选择 IDLE 解锁" :
        step ? "启动中断 · "+stages[step]+(driver ? " / "+errors[driver] : "") :
        !has(1) || !has(2) ? "检查 READY / nFAULT" :
        mismatch ? "板端组 "+group+" 与当前图表不一致" :
        freq==="0.00 kHz" ? "ADC 序列计数未增长" : "App · "+label+" · "+stateNames[state];
      const pair = (n,yes="开",no="关")=>has(n)?yes:no;
      const rows = [
        ["启动",stages[step]],["驱动配置",errors[driver]],
        ["PE7 WAKE",pair(0,"高","低")],["PE14 READY",pair(1,"高","低")],["PE15 nFAULT",pair(2,"高","低")],
        ["VCC 设定",driver && driver<4 ? "未知" : (power & 32 ? "关闭" : [8,10,12,15][power&3]+" V")],
        ["TIM1 / MOE",pair(3)+" / "+pair(4)],["ADC1 / 2",pair(5)+" / "+pair(6)],["控制中断",freq],
        ["母线估算",has(8) && count ? (bus*69.3/4095).toFixed(2)+" V" : "—"],
        ["SPI1",pair(7)],["编码器",pair(10,"正常","未就绪")],
        ["电流零偏",pair(9,"通过","未通过")],["零点标定",pair(11,"有效","无效")],["板端组",String(group)],
        ["最近停机",stops[reason] || String(reason)],["启动 STATUS",driver && driver<6 ? "—" : hex(status)],["POWMNG",driver && driver<4 ? "—" : hex(power)]
      ];
      return {message,rows,mode,state,group,flags,epoch,step,driver,reason,ms,count,warning:!!(step || driver || has(12) || !has(1) || !has(2) || mismatch || freq==="0.00 kHz")};
    }

    function pushTxLog(text, ok) {
      text = String(text).replaceAll("&","&amp;").replaceAll("<","&lt;").replaceAll(">","&gt;");
      const now = new Date();
      const ts = now.toTimeString().slice(0, 8);
      txHistory.unshift({ ts, text, ok });
      if (txHistory.length > 40) txHistory.pop();
      const box = document.getElementById("focTxLog");
      if (box) {
        box.innerHTML = txHistory
          .map(
            (it) =>
              `<div class="foc-tx-row ${it.ok ? "" : "err"}"><span class="mono">${it.ts}</span><span>${it.text}</span></div>`
          )
          .join("");
      }
    }

    function updateSafetyBadge(text = "设备状态未知", mode = null, state = null) {
      const topPill = document.getElementById("focTopStatePill");
      const ctrlPill = document.getElementById("focCtrlStatePill");
      [topPill, ctrlPill].forEach((el) => {
        if (!el) return;
        el.textContent = text;
        el.classList.toggle("is-enabled", state === 2);
        el.classList.toggle("is-disabled", state === 0);
      });

      document.querySelectorAll("[data-foc-mode]").forEach((btn) => {
        btn.classList.toggle("is-active", btn.dataset.focMode === modeKeys[mode]);
      });
    }

    // A write only confirms transport. Require the current link and a fresh
    // query token. No waveform channel, CSV value or UI selection is evidence.
    function resetStatus(text) {
      request++;
      clearTimeout(pollTimer);
      clearTimeout(expiryTimer);
      expected = null;
      previousSample = null;
      publish({message:text || "连接后点击读取硬件", rows:[]});
      updateSafetyBadge(text);
    }

    function queryStatus() {
      if (epoch === null) {
        resetStatus("状态未知 · 需 JustFloat 串口");
        return;
      }
      clearTimeout(pollTimer);
      token = (token % 999999) + 1;
      const sent = token;
      expected = sent;
      invoke("query_foc_status", { epoch, token: sent, detail }).catch(() => {
        if (expected === sent) resetStatus("状态未知 · 查询失败");
      });
    }

    function armExpiry() {
      clearTimeout(expiryTimer);
      expiryTimer = setTimeout(() => {
        const failed = detail;
        detail = false;
        resetStatus(failed ? "硬件查询超时 · 请核对固件与端口" : "状态未知 · 反馈超时");
      }, 1500);
    }

    const subErrors = {
      0:"无驱动错误",10:"初读 STATUS 失败",20:"解锁写失败",21:"解锁回读失败",22:"解锁未生效",
      30:"供电配置读取失败",31:"供电配置写入失败",32:"供电回读失败",33:"档位不匹配",34:"配置期间重新上锁",
      40:"清故障写入失败",50:"上锁写入失败",60:"终检供电读取失败",61:"终检 STATUS 读取失败",
      62:"终检未上锁",63:"终检档位不匹配",70:"STATUS 故障位有效",71:"READY 低",72:"nFAULT 低",
      73:"READY 和 nFAULT 均低",80:"驱动初始化超时"
    };
    function parseDiag(line) {
      const m=/^\[4310-DIAG\] rst=(\w+)\((\d+),0x([0-9a-f]+),([BD])\) /i.exec(line);
      if(!m) return "";
      const d=Object.fromEntries(line.slice(m[0].length).trim().split(/\s+/).map(x=>x.split("=")));
      if(!["init","drv","sub","cnt","ms","hal"].every(k=>/^\d+$/.test(d[k])) ||
         !["i2c","reg","wr","rd","st0","ulk","pm","st1"].every(k=>/^0x[\da-f]+$/i.test(d[k])) ||
         !/^\d+\/\d+$/.test(d.rty)) return "";
      const cause={BOR:"上电或欠压",PIN:"外部复位",SFT:"软件",IWDG:"独立看门狗",WWDG:"窗口看门狗",LPWR:"低功耗",OBL:"选项字节"};
      const init=["完成","驱动","ADC1 校准","ADC2 校准","TIM1 配置","ADC2 启动","ADC1 启动","TIM1 输出","零偏等待中断或超时","零偏无效"];
      return [
        "启动"+(init[d.init]||"未知")+" · "+(subErrors[d.sub]||"未知错误")+"  ("+d.init+"/"+d.drv+"/"+d.sub+")",
        "复位 "+(cause[m[1]]||m[1])+" 0x"+m[3]+" · "+(m[4]==="B"?"Bootloader":"直接启动")+" · 第 "+d.cnt+" 次 · "+d.ms+" ms",
        "HAL "+d.hal+" · I²C "+d.i2c+" · 寄存器 "+d.reg+" 写 "+d.wr+" 读 "+d.rd,
        "STATUS "+d.st0+" → "+d.st1+" · 解锁 "+d.ulk+" · POWMNG "+d.pm+" · 重试 "+d.rty
      ].join("\n");
    }
    let activitySeq=0, diagSeq=0, lastRx=0, reportAt=0, activity="", startup="";
    function renderStartup() {
      const badge=document.getElementById("focActivity");
      if(badge) {
        badge.hidden=!activity;
        badge.textContent=activity;
        badge.title=startup || "工作区 → 硬件调试 → 启动明细";
        badge.classList.toggle("warn",activity!=="波形接收中");
      }
      for(const el of document.querySelectorAll(".wb-startup")) {
        el.textContent=(activity||"未连接 JustFloat 串口")+"\n"+(startup||"点击「启动明细」读取复位来源与驱动记录");
      }
    }
    function updateActivity(a) {
      const valid=epoch!==null && a?.[0]===epoch;
      const now=Date.now();
      if(valid && a[1]!==activitySeq) { activitySeq=a[1]; lastRx=now; }
      const next=epoch===null ? "" : !valid || !activitySeq ? "等待波形" :
        now-lastRx>1500 ? "波形与心跳中断" : a[2] ? "仅心跳 · 未采样" : "波形接收中";
      if(valid && a[3]!==diagSeq) {
        diagSeq=a[3];
        startup=parseDiag(a[4]) || "启动明细格式异常";
        // Retry a missed cold-boot query only on a new diagnostic.
        if(canFollow() && expected===null && snapshot.epoch!==epoch && !switching)queryHardware();
      } else if(next===activity) return;
      activity=next;
      renderStartup();
    }
    function updateLink(link,activityData) {
      const next = link?.[0] ?? null;
      if (epoch !== next) {
        txSession++;
        epoch = next;
        activitySeq=diagSeq=lastRx=reportAt=0;
        activity=null;
        startup="";
        detail = false;
        resetStatus();
        if(epoch!==null && canFollow()) queryHardware();
      }
      updateActivity(activityData);
      const reply = link?.[1];
      if (expected === null || !reply || reply[0] !== expected) return;
      const [, mode, state] = reply;
      if (mode===255 && reply.length===4) {
        expected=null;
        clearTimeout(expiryTimer);
        clearTimeout(pollTimer);
        const cause=["正在等待 OTA","App 栈地址无效或未写入","App 入口越界","App 入口格式错误","OTA 记录长度越界","App 与 OTA 记录 CRC 不符"][reply[3]];
        publish({message:"Bootloader · "+cause,boot:true,warning:true,rows:[["当前程序","Bootloader R2"],["App","未运行"],["原因码",String(reply[3])]]});
        updateSafetyBadge("Bootloader · App 未运行");
        return;
      }
      if (!Number.isInteger(mode) || !ENUM_MODE[mode] || !Number.isInteger(state) || !stateNames[state]) return;
      expected = null;
      const label = MODE_MAP[modeKeys[mode]]?.label || ENUM_MODE[mode].label;
      updateSafetyBadge(`固件反馈 · ${stateNames[state]} · ${label}`, mode, state);
      if (reply.length===13) {
        reportAt=Date.now();
        const report=hardwareReport(reply,label);
        publish(report);
        if(!switching && canFollow() && getProfile().operating_mode!=="grp_"+report.group)
          void switchVofaGroup(report.group,false,epoch);
        if (report.flags & 4096) updateSafetyBadge("急停锁存 · 需 IDLE",mode,0);
      } else publish({message:"基础状态 · "+label+" · "+stateNames[state],rows:[]});
      armExpiry();
      // Only boards that actually replied receive periodic queries.
      pollTimer = setTimeout(queryStatus, 500);
    }

    let txSession=0;
    async function sendCmd(cmdId, value, label, quiet=false) {
      if (cmdId === 0x31) return Number(value)<=7 && switchVofaGroup(Number(value),true);
      const numVal = Number(value);
      if (!Number.isFinite(numVal)) { showToast("请输入有效参数"); return false; }
      if((cmdId===0x62 || cmdId===0x75) && epoch===null) {
        showToast("请先连接 JustFloat 串口"); return false;
      }
      if(cmdId===0x75) {
        if(numVal!==1 || snapshot.epoch!==epoch || snapshot.state!==0 || (snapshot.flags&4096) || Date.now()-reportAt>1500) {
          showToast("请先读取硬件，确认已停机、未锁存急停且参数为 1"); return false;
        }
        if(!window.confirm("将重新初始化驱动、PWM 和 ADC 并重新校零。\n请确认电机已停稳且允许重新上电。完成后保持 IDLE。")) return false;
      }
      const val = numVal;
      const hex = buildFrameHex(cmdId, val);
      const tag = label || `0x${cmdId.toString(16).toUpperCase().padStart(2, "0")}`;
      const affectsState = [0x01, 0x02, 0x03, 0x04, 0x05, 0x07, 0x08, 0x09, 0x38, 0x39,
        0x50, 0x51, 0x54, 0x57, 0x58, 0x5D, 0x63, 0x65, 0x66, 0x67, 0x75, 0xFF].includes(cmdId);
      if (affectsState) {
        txSession++;
        resetStatus("发送中 · 状态未知");
        armExpiry();
      }
      const ticket = request;
      try {
        const res = await invoke("serial_action", {
          args: { action: "send_foc_cmd", cmd_id: cmdId, value: val }
        });
        if (res && res.status === "sent") {
          if (affectsState && ticket === request) {
            const action = ({ 1: "使能", 2: "停止", 255: "急停" })[cmdId] || "变更";
            updateSafetyBadge(`已请求${action} · 待反馈`);
            // Coalesce back-to-back controls, never delay the control itself.
            pollTimer = setTimeout(queryStatus, 80);
          }
          pushTxLog(`[已发送] ${tag} = ${val}  (${hex})`, true);
          deps.onSent?.(tag,val);
          if(!quiet)showToast(`已发送 ${tag} = ${val}`);
          return true;
        } else {
          if (affectsState && ticket === request) resetStatus("状态未知 · 发送失败");
          const detail = (res && res.detail) || "通信未连接";
          pushTxLog(`[未连接] ${tag} = ${val}  (${hex})`, false);
          showToast(`发送失败: ${detail}`);
          return false;
        }
      } catch (e) {
        if (affectsState && ticket === request) resetStatus("状态未知 · 发送失败");
        pushTxLog(`[错误] ${tag}: ${String(e)}`, false);
        showToast(String(e));
        return false;
      }
    }

    async function sendHex(hexStr, label, quiet=false) {
      if(/fffe75/i.test(hexStr.replace(/[\s,:-]/g,""))) {
        showToast("重新初始化请使用硬件调试页或独立的 0x75 指令"); return false;
      }
      resetStatus();
      try {
        const res = await invoke("serial_action", {
          args: { action: "send_hex", hex: hexStr }
        });
        if (res && res.status === "sent") {
          pushTxLog(`[OK] ${label || "HEX"}: ${hexStr}`, true);
          if(!quiet)showToast(`已发送 ${label || "HEX"}`);
          return true;
        } else {
          const detail = (res && res.detail) || "通信未连接";
          pushTxLog(`[未连接] ${label || "HEX"}: ${hexStr}`, false);
          showToast(`发送失败: ${detail}`);
          return false;
        }
      } catch (e) {
        pushTxLog(`[错误] ${String(e)}`, false);
        showToast(String(e));
        return false;
      }
    }

    // Keep the current mapping until the backend commits the recording boundary.
    let switching = false;
    function canFollow(){
      return window.SignalGroups?.auto() && /^grp_[0-8]$/.test(getProfile()?.operating_mode);
    }
    async function switchVofaGroup(grpIdx, sendToMcu, confirmedEpoch=null) {
      const previous = getProfile();
      if (switching || !previous || !Number.isInteger(grpIdx) || !VOFA_GROUPS[grpIdx]) return false;
      switching = true;
      const selectors = ["selMode","focSelVofaGrp"].map(id=>document.getElementById(id)).filter(Boolean);
      const buttons = document.querySelectorAll("#fsGroups button, #wbWorkspace");
      buttons.forEach(b=>b.disabled=true);
      selectors.forEach(s=>s.disabled=true);
      const local=!!VOFA_GROUPS[grpIdx].local;
      const online = !local && sendToMcu && (epoch!==null || deps.isLive?.());
      const align = confirmedEpoch!==null;
      if(local || online){clearTimeout(pollTimer);clearTimeout(expiryTimer);expected=null;}
      const key = mode=>"flux3.layout." + mode;
      const profile = structuredClone(previous);
      try {
        await deps.beforeGroup?.();
        if(align && epoch!==confirmedEpoch) return false;
        const grp = applyGroupToProfile(profile,grpIdx);
        if (previous.operating_mode !== grp.key) {
          // Persist the user's bindings separately for each wire mapping or local group.
          const {plots,channels,math_channels,workbench_pages} = previous;
          localStorage.setItem(key(previous.operating_mode),JSON.stringify({plots,channels,math_channels,workbench_pages}));
          const saved = localStorage.getItem(key(grp.key));
          if (saved) {
            const layout=JSON.parse(saved);
            if(layout.channels?.length>= (local?1:12) && layout.channels.every((c,i)=>c.index===i)) Object.assign(profile,layout);
            else profile.workbench_pages=layout.workbench_pages||[];
          }
          // A new group's controls and telemetry must not inherit another group's bindings.
          else profile.workbench_pages = [];
        } else Object.assign(profile,previous);
        let result;
        if (online) {
          result = await invoke("record_action",{args:{action:"switch",group:grpIdx,profile}});
        } else if (align || (local && deps.isLive?.())) {
          result=await invoke("record_action",{args:{action:"bind",profile,epoch:confirmedEpoch}});
        } else {
          // An offline layout change also supports assigning names to an imported CSV.
          result = await invoke("save_profile",{profile});
        }
        await deps.afterGroup(result.profile || profile);
        if (online) deps.onSent?.("切换 VOFA 组",grpIdx);
        if (local) resetStatus("本地组 · 仅接收映射");
        else if(!align && (online || previous.operating_mode.startsWith("custom_"))) resetStatus();
        if (online && epoch!==null && canFollow()) queryHardware();
        showToast(result.warning || (align?"已跟随板端组号 · ":local?"已切换本地组 · ":online ? "已发送切组指令 · " : "已切换离线布局 · ") + grp.shortName);
        return true;
      } catch (err) {
        showToast("切组失败 · " + String(err));
        return false;
      } finally {
        switching = false;
        buttons.forEach(b=>b.disabled=false);
        selectors.forEach(s=>{
          s.disabled = false;
          s.value = s.id === "selMode" ? getProfile().operating_mode : getProfile().operating_mode.replace("grp_","");
        });
      }
    }

    function bindRangePair(rngId, inpId, cmdId, label, clampMin, clampMax) {
      const rng = document.getElementById(rngId);
      const inp = document.getElementById(inpId);
      if (!rng || !inp) return;
      const clamp = (v) => {
        let n = parseFloat(v);
        if (!Number.isFinite(n)) return NaN;
        if (clampMin !== undefined) n = Math.max(clampMin, n);
        if (clampMax !== undefined) n = Math.min(clampMax, n);
        return n;
      };
      rng.addEventListener("input", () => {
        inp.value = rng.value;
      });
      rng.addEventListener("change", () => {
        const v = clamp(rng.value);
        inp.value = String(v);
        if(cmdId===0x57) return window.WorkbenchCommands.dispatch(cmdId,window.WorkbenchCommands.position(v,"rad"),{send:sendCmd,toast:showToast});
        sendCmd(cmdId, v, label);
      });
      inp.addEventListener("keydown", (e) => {
        if (e.key === "Enter") {
          const v = clamp(inp.value);
          if (!Number.isFinite(v)) return showToast("请填写有效数值");
          inp.value = String(v);
          rng.value = String(v);
          if(cmdId===0x57) return window.WorkbenchCommands.dispatch(cmdId,window.WorkbenchCommands.position(v,"rad"),{send:sendCmd,toast:showToast});
          sendCmd(cmdId, v, label);
        }
      });
    }

    function initDom() {
      // 1. 顶部全局安全控制条（使能 / 停止 / 急停）
      const bindEnable = () => sendCmd(0x01, 0, "使能 START (0x01)");
      const bindStop = () => sendCmd(0x02, 0, "停止 STOP (0x02)");
      const bindEstop = () => sendCmd(0xFF, 0, "急停 E-STOP (0xFF)");
      document.getElementById("btnFocQueryStatus")?.addEventListener("click", () => {
        if (expected !== null) return;
        detail=false;
        resetStatus("正在查询 · 待反馈");
        armExpiry();
        queryStatus();
      });

      ["btnFocEnableTop", "btnFocEnableCtrl"].forEach((id) => {
        const el = document.getElementById(id);
        if (el) el.addEventListener("click", bindEnable);
      });
      ["btnFocStopTop", "btnFocStopCtrl"].forEach((id) => {
        const el = document.getElementById(id);
        if (el) el.addEventListener("click", bindStop);
      });
      ["btnFocEstopTop", "btnFocEstopCtrl"].forEach((id) => {
        const el = document.getElementById(id);
        if (el) el.addEventListener("click", bindEstop);
      });

      // 2. 模式切换按钮（切模式必失能，且可选自动同步 VOFA 显示组）
      document.querySelectorAll("[data-foc-mode]").forEach((btn) => {
        btn.addEventListener("click", async () => {
          const key = btn.dataset.focMode;
          const m = MODE_MAP[key];
          if (!m) return;
          if (!await sendCmd(m.cmd, 0, `切模式 ${m.label}`)) return;
          const chkAutoGrp = document.getElementById("focChkAutoGrp");
          if (chkAutoGrp && chkAutoGrp.checked && m.grp !== null) {
            await switchVofaGroup(m.grp, true);
          }
        });
      });

      // 3. 控制页内的 VOFA 组切换下拉框
      const selCtrlGrp = document.getElementById("focSelVofaGrp");
      if (selCtrlGrp) {
        selCtrlGrp.addEventListener("change", () => {
          const idx = parseInt(selCtrlGrp.value, 10);
          if (!Number.isNaN(idx)) switchVofaGroup(idx, true);
        });
      }

      // 4. 滑块 + 输入框联动（含电流 ±1.5A 安全钳位）
      bindRangePair("focRngRpm", "focInpRpm", 0x15, "目标转速 RPM", -2000, 2000);
      bindRangePair("focRngId", "focInpId", 0x20, "Id 目标电流 A", -1.5, 1.5);
      bindRangePair("focRngIq", "focInpIq", 0x21, "Iq 目标电流 A", -1.5, 1.5);
      bindRangePair("focRngPos", "focInpPos", 0x57, "位置目标 rad", -628, 628);

      // 发送按钮绑定（通用 data-foc-send-input）
      document.querySelectorAll("[data-foc-send-input]").forEach((btn) => {
        btn.addEventListener("click", () => {
          const cmdId = parseInt(btn.dataset.focCmd, 16);
          const inp = document.getElementById(btn.dataset.focSendInput);
          if (!inp || Number.isNaN(cmdId)) return;
          let val = parseFloat(inp.value);
          if (!Number.isFinite(val)) return showToast("请填写有效数值");
          if (cmdId === 0x20 || cmdId === 0x21 || cmdId === 0x68 || cmdId === 0x12) {
            val = Math.max(-1.5, Math.min(1.5, val));
            inp.value = String(val);
          }
          if (cmdId===0x57) return window.WorkbenchCommands.dispatch(cmdId,window.WorkbenchCommands.position(val,"rad"),{send:sendCmd,toast:showToast});
          try { window.WorkbenchCommands.validate(cmdId,val); } catch(err) {return showToast(err.message);}
          sendCmd(cmdId, val, btn.dataset.focLabel || undefined);
        });
      });

      // 快捷固定值按钮（通用 data-foc-quick-cmd）
      document.querySelectorAll("[data-foc-quick-cmd]").forEach((btn) => {
        btn.addEventListener("click", () => {
          const cmdId = parseInt(btn.dataset.focQuickCmd, 16);
          const val = parseFloat(btn.dataset.focVal || "0");
          const label = btn.dataset.focLabel || btn.textContent.trim();
          const confirmMsg = btn.dataset.focConfirm;
          if (confirmMsg && !window.confirm(confirmMsg)) return;
          // 同步更新归零/快捷位置输入框
          if (cmdId === 0x15) {
            const inp = document.getElementById("focInpRpm");
            const rng = document.getElementById("focRngRpm");
            if (inp) inp.value = String(val);
            if (rng) rng.value = String(val);
          } else if (cmdId === 0x21) {
            const inp = document.getElementById("focInpIq");
            const rng = document.getElementById("focRngIq");
            if (inp) inp.value = String(val);
            if (rng) rng.value = String(val);
          } else if (cmdId === 0x57) {
            const inp = document.getElementById("focInpPos");
            const rng = document.getElementById("focRngPos");
            if (inp) inp.value = String(val);
            if (rng) rng.value = String(Math.max(-12.56, Math.min(12.56, val)));
          }
          if(cmdId===0x57) return window.WorkbenchCommands.dispatch(cmdId,window.WorkbenchCommands.position(val,"rad"),{send:sendCmd,toast:showToast});
          sendCmd(cmdId, val, label);
        });
      });

      // 5. USB OTA 引导触发按钮
      const btnOta = document.getElementById("btnFocTriggerOta");
      if (btnOta) {
        btnOta.addEventListener("click", () => {
          if (!window.confirm("确定发送 USB OTA 引导命令 (4F 54 41 01)？\n下位机将立即复位并进入 Bootloader 等待固件烧录。")) {
            return;
          }
          sendHex("4F 54 41 01", "USB OTA 引导触发");
        });
      }

      // 6. 自定义 7 字节指令发送器
      const selCustom = document.getElementById("focCustomCmdSel");
      const inpCustomVal = document.getElementById("focCustomCmdVal");
      const lblPreview = document.getElementById("focCustomHexPreview");
      const btnCustomSend = document.getElementById("btnFocCustomSend");
      if (selCustom && inpCustomVal) {
        selCustom.innerHTML = CMD_CATALOG.map(
          (c) =>
            `<option value="${c.id}">0x${c.id.toString(16).toUpperCase().padStart(2, "0")} — ${c.name}</option>`
        ).join("");
        const refreshPreview = () => {
          const cid = parseInt(selCustom.value, 10) || 0;
          const v = parseFloat(inpCustomVal.value) || 0;
          inpCustomVal.disabled = cid===0x6E || cid===0x6F;
          if (lblPreview) lblPreview.textContent = inpCustomVal.disabled ? "自动分配查询号" : buildFrameHex(cid, v);
        };
        selCustom.addEventListener("change", () => {
          const cid = parseInt(selCustom.value, 10);
          const hit = CMD_CATALOG.find((c) => c.id === cid);
          if (hit) inpCustomVal.value = String(hit.defVal);
          refreshPreview();
        });
        inpCustomVal.addEventListener("input", refreshPreview);
        if (btnCustomSend) {
          btnCustomSend.addEventListener("click", () => {
            const cid = parseInt(selCustom.value, 10);
            const v = inpCustomVal.valueAsNumber;
            if (cid === 0x6F) return queryHardware();
            if (cid === 0x6E) return document.getElementById("btnFocQueryStatus").click();
            if (!Number.isFinite(v)) return showToast("请输入有效参数");
            const hit = CMD_CATALOG.find((c) => c.id === cid);
            if (window.WorkbenchCommands) return window.WorkbenchCommands.dispatch(cid,v,{send:sendCmd,toast:showToast});
            sendCmd(cid, v, hit?.name);
          });
        }
        refreshPreview();
      }

      updateSafetyBadge();
    }

    return {
      initDom,
      updateLink, renderStartup, queryHardware, queryBasic:()=>document.getElementById("btnFocQueryStatus").click(), hardware:()=>snapshot,
      sendCmd,
      sendHex,
      txSession:()=>txSession,
      cancelDrag:()=>{txSession++;},
      switchVofaGroup,
      syncGroupSelector(opMode) {
        const m = String(opMode || "grp_3").match(/^grp_(\d)$/);
        if (m) {
          const selCtrl = document.getElementById("focSelVofaGrp");
          if (selCtrl) selCtrl.value = m[1];
        }
      }
    };
  }

  window.Foc4310 = {
    GROUPS: VOFA_GROUPS,
    CMD_CATALOG,
    applyGroupToProfile,
    buildFrameHex,
    createController
  };
})();
