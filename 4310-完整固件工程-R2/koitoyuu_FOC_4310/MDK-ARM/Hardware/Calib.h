#ifndef __CALIB_H_
#define __CALIB_H_

/**** 头文件 ****/
#include "main.h"


/* 校准数据存 Flash 最后一页（第 63 页 0x0801F800~0x0801FFFF）。
 * 校验三重：魔数 + 版本号 + 累加和，任一不过就用 Moto.h 默认值。
 * ⚠ Keil "Erase Full Chip" 会抹掉校准数据。 */

#define CALIB_FLASH_ADDR        (0x0801F800u)       /* 最后一页起始 */
#define CALIB_FLASH_PAGE_SIZE   (0x800u)            /* 页大小 2 KB */
#define CALIB_MAGIC             (0x4310C0DEu)       /* 魔数 */
#define CALIB_VERSION           (1u)                /* 结构版本 */

/* 预留带宽范围。Calib_Load 不用校准页中的 PI 字段覆盖运行增益。 */
#define CALIB_BW_MIN_HZ         (10.0f)
#define CALIB_BW_MAX_HZ         (5000.0f)

/* 校准数据 32 字节，8 字节对齐 */
typedef struct
{
    uint32_t magic;         /* CALIB_MAGIC */
    uint32_t version;       /* CALIB_VERSION */
    float    theta_off;     /* 电角度零点 rad */
    float    enc_dir;       /* 编码器方向 +1 / −1 */
    float    cur_kp;        /* 电流环 Kp V/A */
    float    cur_ki;        /* 电流环 Ki 增量 V/A（= Ki×Ts） */
    uint32_t sum;           /* 前 24 字节按 32 位字累加 */
    uint32_t reserved;      /* 凑满 32 字节 */
} Calib_Data;


/* 以单圈机械角分为 1024 格，正反转均值用于减小方向相关分量。
 * 页内偏移 0x000 为校准记录（32 B），0x040 为齿槽表（1048 B）。 */
#define COG_FLASH_OFFSET    (0x040u)        /* 页内偏移 */
#define COG_MAGIC           (0x434F4732u)   /* "COG2"（升级 1024 点，自动作废旧 512 点坏表） */
#define COG_N               (1024)          /* 表长：一转 1024 点（0.35°/点，24N28P 168 次齿槽 ≈6.1 点/周期） */
#define COG_HOLD_MS         (20)            /* 每点采样时长 ms（逐点备用） */
#define COG_SETTLE_MAX_MS   (60)            /* 逐点等待超过此时间后可放宽到保持角门限，单位 ms。 */

#define COG_REVS            (2)             /* 每方向完整采样圈数 */
#define COG_HOLD_IQ         (0.08f)         /* 逐点模式 Iq 垫底 A（连续扫描模式置 0，严禁削顶波形） */
#define COG_SPIN_RPM        (30.0f)         /* 逐点模式设置角度环阈值时的参考转速，单位 rpm。 */

/* 定位判据（逐点备用） */
#define COG_SETTLE_ANG      (0.003f)        /* rad 进入采样判据 |角误差| < 半 bin */
#define COG_HOLD_ANG        (0.005f)        /* rad 采样门控角误差上限 */
#define COG_SETTLE_RPM      (12.0f)         /* rpm 采样门控转速上限 */

#define COG_HOLD_SPD_MAX    (6.0f)          /* rpm 标定位置保持专用转速上限 */
#define COG_SETTLE_MIN_TICK (2u)            /* 稳定需连续保持拍数（1kHz → 2 ms） */
#define COG_POINT_MAX_TICK  (300u)          /* 保留常量。逐点等待的兜底条件实际为超过 COG_TICK_HZ 拍。 */

#define COG_SAMP_WIN        (12u)           /* 采样窗（逐点备用） */
#define COG_SAMP_MIN        (3u)            /* 每点最少有效样本数，不足时由邻点圆周插值补齐 */

/* 使用固定等效延时进行相位超前，不随当前 PI 带宽自动重算。 */
#define COG_COMP_ADVANCE    (1)             /* 1 = 启用相位超前校正 */
#define COG_COMP_DELAY_S    (0.00042f)      /* s Iq→转矩等效延迟（450 Hz 电流环匹配值） */
#define COG_MEAN_LSB_A      (0.0001f)       /* A 正转均值缓存 1 LSB = 0.1 mA（±3.27 A 不溢出） */

/* 有感闭环连续扫描法参数 */
#define COG_SCAN_RPM        (4.0f)          /* rpm 匀速扫描转速（15 s/圈，168 次齿槽 = 11.2 Hz） */
#define COG_SCAN_SETTLE_MS  (1500u)         /* ms 起步等闭环稳速、不采样且不计圈 */
#define COG_SCAN_TIMEOUT_MS (120000u)       /* ms 单趟超时 2 分钟 */
#define COG_MAX_COMP_A      (0.50f)         /* A 补偿电流硬上限（安全阀） */
#define COG_TICK_HZ         (1000u)         /* Hz 标定状态机节拍（主循环 1 ms） */

typedef struct
{
    uint32_t magic;         /* COG_MAGIC */
    uint16_t n;             /* = COG_N */
    uint16_t flags;         /* bit0 = 表有效 */
    float    lsb_a;         /* A 每个 int8 LSB */
    float    amp_a;         /* A 齿槽补偿峰值（诊断） */
    uint32_t sum;           /* 全结构校验和（跳过 sum 字段自身） */
    uint32_t reserved;      /* 对齐 8 字节 */
    int8_t   tab[COG_N];    /* 补偿电流表（按机械角 1024 点索引） */
} Cog_Data;                 /* 24 + 1024 = 1048 字节（8 字节对齐） */

/* 齿槽表（RAM 镜像）：calib_cog.c 定义，calib_flash.c 读写用 */
extern Cog_Data g_cog;

/* 模块内部：齿槽表的校验和（calib_cog.c 计算，calib_flash.c 存取） */
uint32_t Cog_CheckSum(const Cog_Data *d);

/* 标定状态机（上报用）⚠ 1~6 必须是"进行中"，Cog_AutoBusy 靠区间判断 */
#define COG_ST_IDLE         (0u)    /* 没在标定 */
#define COG_ST_PREP         (1u)    /* 准备：停车、切 Speed_Mode、清累加器 */
#define COG_ST_SPIN_F       (2u)    /* 连续扫描，正反向共用 */
#define COG_ST_POINT        (3u)    /* 逐点定位 + 采样 */
#define COG_ST_STOP1        (4u)    /* 正转完停 1 s */
#define COG_ST_STOP2        (5u)    /* 反转结束后延时约 0.5 s。 */
#define COG_ST_CALC         (6u)    /* 合并两趟数据、补缺、滤波并量化。 */
#define COG_ST_DONE         (7u)    /* RAM 表生成完成。保存由主循环另行处理。 */
#define COG_ST_FAIL         (8u)    /* 标定失败。Cog_Bad 反映缺格数或超时标记，不能区分全部原因。 */
#define COG_ST_ABORT        (9u)    /* 被中止 */

/**** 齿槽前馈函数 ****/
void    Cog_Load(void);                 /* 从 Flash 读进 RAM */
uint8_t Cog_IsValid(void);              /* 1 = 表有效 */
void    Cog_StartAuto(uint8_t spin);    /* spin 非零时连续扫描，零时逐点定位。 */
void    Cog_Abort(void);                /* 中止 */
void    Cog_AutoPoll(void);             /* 主循环每 1 ms 调用 */
uint8_t Cog_TakeSaveFlag(void);         /* 主循环调：1 = 有待写齿槽表 */
uint8_t Cog_AutoBusy(void);             /* 1 = 标定进行中 */
uint8_t Cog_State(void);                /* 当前状态 COG_ST_* */
uint8_t Cog_Erase(void);                /* 擦掉表 */
float   Cog_Comp(void);                 /* 按当前 enc_raw 查表 → 补偿电流 A */
uint16_t Cog_Idx(void);                 /* 当前查表索引 */
uint16_t Cog_Bin(void);                 /* 当前处理的 bin 号 0~COG_N-1 */
uint16_t Cog_BinsCovered(void);         /* 当前方向的覆盖数快照，O(1) */
int16_t Cog_Raw(void);                  /* 当前表项原始 int8 */
uint8_t Cog_Bad(void);                  /* 缺格计数饱和到 255，扫描超时也可置为 255。 */
float   Cog_Amp(void);                  /* 补偿峰值 A */


/**** 函数 ****/

/* @brief 校验通过后读回电角度零点、方向并尝试载入齿槽表。返回 1 表示主记录有效。 */
uint8_t Calib_Load(void);

/* @brief 停机确认后重写校准记录及齿槽表并回读比对。返回 1 表示成功。 */
uint8_t Calib_Save(void);

/* @brief 整页擦除，Flash 中的校准记录和齿槽表同时丢失。返回 1 表示成功。 */
uint8_t Calib_Erase(void);

/** @brief Flash 里有没有有效校准（只判断不加载）
 * @return 1 = 有 */
uint8_t Calib_IsValid(void);


/**** 测量：把校准值算出来（结果填进 M0_Param，保存另调 Calib_Save）****/

/** @brief 电角度零点标定 —— 运行中累加，每个控制周期调
 * 必须转起来标（静止 ALIGN 会被齿槽卡住，零点不确定度 ±15° 电角度）；
 * 单方向标还会混进负载角 δ，所以正反各一趟取平均。
 * 只在 ol_stage == OL_RUN 且电频率 ≥5 Hz 时累加。 */
void Calib_ThetaAccum(void);

/** @brief 清空累加器 */
void Calib_ThetaReset(void);

/** @brief 用累积角差算 theta_off
 * @return 1 = 数据够（≥200 点） */
uint8_t Calib_ThetaFinalize(void);

/* 正反两趟标定接口：δ 随转向反号、真零点不反号 → 取平均抵消
 * 开始 → PairReset；正转收尾 → FinalizeTo(0) + ThetaReset；
 * 反转收尾 → FinalizeTo(1)；存 Flash 前 → PairFinish（才写 theta_off） */
void    Calib_ThetaPairReset(void);
uint8_t Calib_ThetaFinalizeTo(uint8_t half);    /* half: 0 = 正转, 1 = 反转 */
uint8_t Calib_ThetaPairFinish(void);            /* 两趟取平均并写入 */

/** @brief 编码器方向自检 —— 运行时反复调，自动收敛
 * 比较编码器角增量符号与指令电角速度符号，连续 5 个 20 ms 窗同向才改。
 * 方向错了闭环变正反馈，会飞车。 */
void Calib_EncDirCheck(void);

/** @brief 标定状态摘要：1 = 方向和零点都像样了 */
uint8_t Calib_IsReady(void);


/* 自动标定按正、反两趟开环运行。每趟先对齐和升频，再从 RUN 计时采样。
 * 目标 ±100 rpm，匀速采样 1.5 s，单趟总时限 8 s。停机等待由 CALA_T_STOP_MS 控制。
 * 组 6 的 CH3 上报进度 11～18。1 为成功，20～24 分别表示一般失败、样本不足、数据异常、写入失败和中止。 */

#define CAL_FAIL_UNKNOWN    (20u)
#define CAL_FAIL_FEWPTS     (21u)
#define CAL_FAIL_BADDATA    (22u)
#define CAL_FAIL_FLASH      (23u)
#define CAL_FAIL_ABORT      (24u)

/** @brief 启动一键自动标定（已在跑就忽略） */
void    Calib_AutoStart(void);

/** @brief 中止自动标定 */
void    Calib_AutoAbort(void);

/** @brief 主循环调，非阻塞推进状态机 */
void    Calib_AutoPoll(void);

/** @brief 1 = 正在自动标定中 */
uint8_t Calib_AutoBusy(void);


#endif // __CALIB_H_
