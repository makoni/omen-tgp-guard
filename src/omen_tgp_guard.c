// SPDX-License-Identifier: GPL-2.0-only
/*
 * omen_tgp_guard — сторож для снятия лимита мощности GPU на HP OMEN MAX 16.
 *
 * РАБОТАЕТ. Лимит мощности снимается со 80 до 175 Вт. Замерено 2026-08-18 на
 * llama-bench (Qwen3.8-27B UD-Q3_K_XL), 51-77 выборок под нагрузкой в каждой фазе:
 *
 *                      заперт      снят
 *   мощность средняя   79.4 Вт   169.7 Вт
 *   мощность макс      80.9      174.7
 *   частота SM         1426 МГц  2141 МГц
 *   температура макс   64 °C     80 °C
 *   pp512              697.5     1020.3   (+46%)
 *   tg512              20.75     31.18    (+50%)
 *
 * Последовательность из трёх шагов, порядок важен:
 *   1. WMI 0x10 — чтение числа вентиляторов (fan_count_trigger)
 *   2. WMI 0x1a — тепловой профиль {0xFF, 0x01}  (thermal_profile_set)
 *   3. WMI 0x22 — флаги CTGP=1 DTGP=1            (gpu_modes_write)
 *
 * Недостающим звеном был ПЕРВЫЙ шаг. Четыре прогона с шагами 2 и 3 не давали ни
 * ватта разницы, хотя прошивка флаги принимала и перечитывание их подтверждало.
 * Я считал 0x10 обычным запросом данных — а в штатном hp-wmi эта функция зовётся
 * hp_wmi_get_fan_count_userdefine_trigger, и слово «trigger» в имени было прямой
 * подсказкой: обращение имеет побочный эффект в контроллере EC. Смотреть надо
 * было на то, что команда делает, а не на то, что она возвращает.
 *
 * Тепловой профиль посылаем 0x31, и он работает: замеры выше сделаны именно с
 * ним, а параметр модуля по умолчанию равен ему же. Ранняя догадка, что нашей
 * плате нужен 0x01 из семейства victus_s, опровергнута замером — оставляю
 * пометку, чтобы не возвращаться. Причина, по которой шаг вообще нужен, другая:
 * 8D87 отсутствует в списках плат штатного hp-wmi (там есть 8D41), поэтому
 * NPCF.MODE у нас остаётся нулём и двух флагов CTGP/DTGP не хватает. Подробный
 * разбор — у thermal_profile_set().
 *
 * Ядро 7.1 умеет это само (8D87 добавлена в hp-wmi 2026-04-10), но ждать его не
 * понадобилось: всё работает на Ubuntu с ядром 7.0.
 *
 * ОТКРЫТЫЙ ВОПРОС: 80 °C достигнуто за 75 секунд нагрузки. Для долгих прогонов
 * порог надо подбирать, возможно с управлением вентиляторами — под 170 Вт это
 * уже не безобидно.
 *
 * Каркас безопасности (проверен на этапе 1, шесть тестов из шести):
 *
 *   - проверка платы по DMI, отказ загружаться на чужом железе;
 *   - сторожевой таймер: разгон снимается сам, если пользовательский надзиратель
 *     перестал подавать признаки жизни;
 *   - взвести разгон нельзя, пока нет свежего сигнала.
 *
 * Зачем так. Температуру GPU ядру взять негде: проприетарный драйвер NVIDIA не
 * отдаёт ни hwmon, ни термозону, она доступна только через NVML из
 * пользовательского пространства. Значит измерять придётся снаружи. Но в
 * известной реализации от сообщества снаружи находилось и ПРИНУЖДЕНИЕ, из-за
 * чего защита отказывала в открытую: демон умирал, а карта оставалась
 * разблокированной на 175 Вт, и никто об этом не узнавал.
 *
 * Здесь наоборот: измеряет пользовательское пространство, а гасит ядро. Пропал
 * сигнал по любой причине — упал демон, завис nvidia-smi, systemd исчерпал
 * попытки перезапуска, кто-то убил процесс — ядро снимает разгон само.
 *
 * ОПАСНОСТЬ ПРИ ВЫКЛЮЧЕНИИ (S5). Не наша находка: автор 5080-Unlock_Linux описал
 * её в docs/S5-SAFETY.md после нашего issue #5, на той же плате 8D87. Документирую
 * здесь, чтобы не исследовать заново.
 * https://github.com/IzzieBoopers/5080-Unlock_Linux/blob/main/docs/S5-SAFETY.md
 *
 * Две независимые беды складываются:
 *
 *   1. При `systemctl poweroff` модуль НЕ выгружается, значит guard_exit() не
 *      зовётся и CTGP/DTGP уходят в S5 взведёнными. Прошивка держит ПРЕДЕЛ, а не
 *      последний отсчёт ваттметра, поэтому «в простое 6 Вт» ни о чём не говорит.
 *      Признак: nvidia-powerd пишет «Error(1f) in setting the short timescale
 *      limit (0)» — это разгон, всё ещё взведённый на выключении.
 *   2. ACPI XHC4 (у нас 0000:c5:00.4, это usb7 и usb8) остаётся под питанием в
 *      S5. ЛЮБОЕ устройство на нём, кроме хаба, способно удержать USB-остров
 *      живым, и тогда _OFF для дискретной карты не выполняется: машина висит в
 *      неполном soft-off, линия питания GPU под напряжением. Камера и клавиатура
 *      сидят на XHC0/XHC1, они тут не при чём.
 *
 * Вместе это значит: закрыл крышку, убрал в сумку, выдернул из сети — и линия на
 * 175 Вт работает от батареи без обдува. Автор называет это способным убить
 * ноутбук, и на нашей плате это проверено им, а не предположено.
 *
 * ЧТО ПРИКРЫВАЕТ. Две линии, независимые друг от друга:
 *
 *   1. Уведомление о выключении в ядре, register_reboot_notifier() — см.
 *      guard_reboot_notify() и disarm_for_shutdown(). Работает на poweroff,
 *      reboot и halt, не зависит ни от systemd, ни от очереди работ, и смотрит
 *      на флаги в прошивке, а не на guard.armed. Это основная защита.
 *   2. ExecStopPost службы пишет 0 в armed при её остановке — раньше по времени,
 *      чем уведомление, и работает даже если уведомление почему-то не встало.
 *
 * ЧЕГО НЕ ПРИКРЫВАЕТ, и это важно не забыть:
 *
 *   - Сторожевой таймер тут НЕ помогает. Он снимает разгон по пропаже сигнала
 *     через delayed_work, но на выключении ядро уже сворачивается и очередь
 *     работ может не успеть провернуться. Таймаут 5000 мс — это целая вечность
 *     по меркам shutdown. Считать watchdog защитой от S5 нельзя.
 *   - Аварийные пути уведомления пропускают: kexec, sysrq-b, паника, снятие
 *     питания кнопкой. Тут не поможет ничто программное.
 *   - Вторая половина опасности (XHC4) вообще не про модуль: это поведение
 *     платы. Привычка остаётся прежней — не оставлять ничего в правых портах
 *     перед тем, как закрыть и убрать ноутбук.
 *
 * Интерфейс в /sys/kernel/omen_tgp_guard/:
 *   heartbeat  (w)  любая запись продлевает срок; подаётся раз в timeout/2
 *   armed      (rw) 1 — взвести (нужен свежий сигнал), 0 — снять
 *   state      (r)  состояние, возраст сигнала, таймаут, счётчик срабатываний
 *   gpu_modes  (r)  что прошивка думает о флагах CTGP/DTGP прямо сейчас
 */

#include <linux/acpi.h>
#include <linux/dmi.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/kobject.h>
#include <linux/module.h>
#include <linux/delay.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/reboot.h>
#include <linux/sysfs.h>
#include <linux/wmi.h>
#include <linux/workqueue.h>

#define GUARD_NAME		"omen_tgp_guard"
#define SUPPORTED_BOARD		"8D87"
#define SUPPORTED_PRODUCT	"OMEN MAX Gaming Laptop 16-ak0xxx"

/* Интерфейс HP BIOS WMI. Значения взяты из штатного драйвера hp-wmi ядра и из
 * разбора, выполненного проектом IzzieBoopers/5080-Unlock_Linux: сами по себе
 * они не выводятся, нужен дамп ACPI и эталон в виде Windows-утилиты. */
#define HPWMI_BIOS_GUID			"5FB7F034-2C63-45E9-BE91-3D44E2C707E4"
#define HPWMI_SIGNATURE			0x55434553
#define HPWMI_GM			0x20008
#define HPWMI_GET_GPU_THERMAL_MODES	0x21
#define HPWMI_SET_GPU_THERMAL_MODES	0x22
#define HPWMI_SET_PERFORMANCE_MODE	0x1a
#define HPWMI_FAN_COUNT_GET_QUERY	0x10

/* Тепловой профиль «производительность» для линейки OMEN v1. */
#define HP_THERMAL_OMEN_V1_PERFORMANCE	0x31
#define HPWMI_RET_UNKNOWN_COMMAND	0x03
#define HPWMI_RET_UNKNOWN_CMDTYPE	0x04

/* Сколько раз перечитывать флаги, убеждаясь что запись прижилась. Прошивка
 * применяет её не мгновенно и иногда молча игнорирует. */
#define APPLY_RETRIES		5
#define APPLY_SETTLE_MS		120
/* На выключении лучше уложиться в полсекунды, чем добиваться идеала. Замерено
 * 2026-08-25 на выгрузке со взведёнными флагами: снятие заняло 131 мс, то есть
 * две попытки из трёх — запись, пауза, подтверждающее чтение. */
#define SHUTDOWN_RETRIES	3

struct bios_args {
	u32 signature;
	u32 command;
	u32 commandtype;
	u32 datasize;
	u8 data[];
};

struct bios_return {
	u32 sigpass;
	u32 return_code;
};

/*
 * Формат пакета выверен по дизассемблированной прошивке этой машины (SSDT4,
 * методы GC21 и GC22), а не по чужому коду. Что делает прошивка:
 *
 *   GC21 (чтение) возвращает четыре байта:
 *       [0] = \_SB.NPCF.CTGP
 *       [1] = \_SB.NPCF.DTGP
 *       [2] = \_SB.PCI0.LPC0.EC0.DSTA
 *       [3]   НЕ ЗАПОЛНЯЕТСЯ ВООБЩЕ — всегда ноль
 *
 *   GC22 (запись) читает те же четыре байта, причём четвёртый присваивает в
 *   локальную переменную и больше нигде не использует.
 *
 * Отсюда две поправки к именам из реализации сообщества: второй флаг называется
 * DTGP (Dynamic TGP), а не PPAB, а четвёртый байт — не slowdown_temp, а мёртвое
 * поле. Именно поэтому мы читали оттуда ноль.
 */
struct gpu_power_modes {
	u8 ctgp;
	u8 dtgp;
	u8 dstate;
	u8 reserved;	/* прошивка это поле не читает и не пишет */
};

#define TIMEOUT_MS_MIN		1000U
#define TIMEOUT_MS_MAX		60000U
#define TIMEOUT_MS_DEFAULT	5000U

static unsigned int timeout_ms = TIMEOUT_MS_DEFAULT;
module_param(timeout_ms, uint, 0644);
MODULE_PARM_DESC(timeout_ms,
		 "Через сколько мс без heartbeat снимать разгон (1000-60000)");

static unsigned int thermal_profile = HP_THERMAL_OMEN_V1_PERFORMANCE;
module_param(thermal_profile, uint, 0644);
MODULE_PARM_DESC(thermal_profile,
		 "Тепловой профиль, отправляемый перед взводом (0-255, 0x31 для OMEN v1; 0 — не отправлять)");

static bool force_unsupported;
module_param(force_unsupported, bool, 0444);
MODULE_PARM_DESC(force_unsupported,
		 "Грузиться на непроверенной плате (небезопасно; по умолчанию N)");

static struct {
	struct kobject *kobj;
	struct delayed_work watchdog;
	struct mutex lock;		/* защищает armed и счётчики */
	bool armed;
	unsigned long last_beat;	/* jiffies, обновляется из sysfs */
	u64 trips;			/* сколько раз сторож снимал разгон */
	bool verified;			/* последняя запись подтверждена перечитыванием */
	bool reboot_nb_registered;
} guard;

/* --- WMI: только чтение -------------------------------------------------- */

/* Соответствие размера выходного буфера идентификатору метода — как в штатном
 * hp_wmi_perform_query. */
static int encode_method_id(int outsize)
{
	if (outsize > 4096)
		return -EINVAL;
	if (outsize > 1024)
		return 5;
	if (outsize > 128)
		return 4;
	if (outsize > 4)
		return 3;
	if (outsize > 0)
		return 2;
	return 1;
}

static int hp_gm_query(u32 cmdtype, void *buf, int insize, int outsize)
{
	struct acpi_buffer input, output = { ACPI_ALLOCATE_BUFFER, NULL };
	struct bios_args *args = NULL;
	union acpi_object *obj = NULL;
	struct bios_return *rsp;
	int mid, padded_in, out_len, ret = 0;
	size_t args_sz;
	acpi_status ast;

	mid = encode_method_id(outsize);
	if (mid < 0)
		return mid;

	padded_in = max(insize, 128);
	args_sz = struct_size(args, data, padded_in);
	args = kzalloc(args_sz, GFP_KERNEL);
	if (!args)
		return -ENOMEM;

	args->signature = HPWMI_SIGNATURE;
	args->command = HPWMI_GM;
	args->commandtype = cmdtype;
	args->datasize = insize;
	if (insize > 0)
		memcpy(args->data, buf, insize);

	input.length = args_sz;
	input.pointer = args;

	ast = wmi_evaluate_method(HPWMI_BIOS_GUID, 0, mid, &input, &output);
	if (ACPI_FAILURE(ast)) {
		pr_err(GUARD_NAME ": WMI cmdtype=0x%x не выполнен: %s\n",
		       cmdtype, acpi_format_exception(ast));
		ret = -EIO;
		goto out;
	}

	obj = output.pointer;
	if (!obj || obj->type != ACPI_TYPE_BUFFER ||
	    obj->buffer.length < sizeof(*rsp)) {
		pr_err(GUARD_NAME ": WMI cmdtype=0x%x: некорректный ответ\n", cmdtype);
		ret = -EINVAL;
		goto out;
	}

	rsp = (struct bios_return *)obj->buffer.pointer;
	if (rsp->return_code) {
		if (rsp->return_code == HPWMI_RET_UNKNOWN_COMMAND ||
		    rsp->return_code == HPWMI_RET_UNKNOWN_CMDTYPE)
			pr_err(GUARD_NAME ": прошивка не знает команду 0x%x\n", cmdtype);
		else
			pr_warn(GUARD_NAME ": прошивка вернула ошибку 0x%x (cmdtype=0x%x)\n",
				rsp->return_code, cmdtype);
		ret = -EIO;
		goto out;
	}

	if (outsize) {
		/* Ответ может быть короче запрошенного — копируем сколько есть,
		 * остаток обнуляем, чтобы наверх не ушёл мусор из стека. */
		out_len = min(outsize, (int)obj->buffer.length - (int)sizeof(*rsp));
		memcpy(buf, (u8 *)rsp + sizeof(*rsp), out_len);
		if (out_len < outsize)
			memset((u8 *)buf + out_len, 0, outsize - out_len);
	}

out:
	kfree(obj);
	kfree(args);
	return ret;
}

static int gpu_modes_read(struct gpu_power_modes *modes)
{
	int ret;

	ret = hp_gm_query(HPWMI_GET_GPU_THERMAL_MODES, modes, sizeof(*modes),
			  sizeof(*modes));
	if (ret) {
		/* На части прошивок команда принимается только с пустым входом. */
		memset(modes, 0, sizeof(*modes));
		ret = hp_gm_query(HPWMI_GET_GPU_THERMAL_MODES, modes, 0,
				  sizeof(*modes));
	}
	return ret;
}

/* --- WMI: запись --------------------------------------------------------- */

/*
 * Здесь два сознательных отличия от известной реализации сообщества.
 *
 * Первое: мы НЕ трогаем ACPI-метод AFNC (\_SB.PCI0.GPPA.VGA.AFNC), и это
 * подтвердилось разбором таблиц — метод определён единственный раз, в
 * Scope (\_SB.PCI0.GPPA.VGA), а это ВСТРОЕННАЯ AMD. Наша NVIDIA живёт по пути
 * \_SB.PCI0.GPP9.PEGP, и AFNC под GPP9 есть только внешней ссылкой под
 * CondRefOf, которая у нас не разрешается. Отладочная строка метода —
 * FEA-ASL-ATIF-AFNC, то есть интерфейс AMD. Тот путь адресован не той карте, и
 * лимит снялся без него.
 *
 * Второе (пересмотрено на этапе 4): тепловой профиль командой 0x1a мы всё-таки
 * посылаем. Сначала я решил, что штатный hp-wmi уже сделал это через
 * platform_profile — но нашей платы 8D87 в его списке нет, так что не сделал.
 * Подробнее у thermal_profile_set.
 *
 * Остальные поля пакета переносятся из свежего чтения без изменений: меняем
 * ровно два байта, которые нам нужны.
 */
static int gpu_modes_write(bool on, const struct gpu_power_modes *cur)
{
	struct gpu_power_modes set = {
		.ctgp = on ? 1 : 0,
		.dtgp = on ? 1 : 0,
		.dstate = cur->dstate,	/* уходит в EC0.DSTA — возвращаем как было */
		.reserved = 0,
	};

	return hp_gm_query(HPWMI_SET_GPU_THERMAL_MODES, &set, sizeof(set), 0);
}

/*
 * Тепловой профиль, команда 0x1a. Пакет — два байта {0xFF, профиль}: первый
 * уходит в контроллер EC, второй прошивка (метод GC1A) записывает в
 * \_SB.NPCF.MODE, то есть в то же устройство NPCF, где лежат CTGP и DTGP.
 *
 * Зачем это нам. В списке плат штатного hp-wmi есть 8D41, но НЕТ нашей 8D87.
 * Значит на 8D41 ядро само посылает профиль 0x31 и NPCF.MODE там выставлен —
 * поэтому там хватало добавить CTGP/DTGP, о чём и писало сообщество. У нас же
 * MODE остаётся нулём, и двух флагов недостаточно: измерено, ни ватта разницы.
 *
 * Обратно на диспетчер не переключаем: значение 0x31 соответствует
 * platform_profile=performance, который в системе и так выставлен.
 */
static int thermal_profile_set(u8 profile)
{
	u8 buf[2] = { 0xFF, profile };

	return hp_gm_query(HPWMI_SET_PERFORMANCE_MODE, buf, sizeof(buf), 0);
}

/*
 * Чтение числа вентиляторов, команда 0x10. Значение нам не нужно — важно само
 * обращение: в штатном hp-wmi эта функция называется
 * hp_wmi_get_fan_count_userdefine_trigger и вызывается ПЕРВОЙ, до профиля и до
 * флагов. Судя по имени, обращение переключает что-то в контроллере EC, то есть
 * это не запрос данных, а побочный эффект.
 *
 * Это единственный шаг последовательности upstream, который мы пропускали на
 * этапах 3 и 4 — а мощность там не двигалась ни на ватт. Если дело было в нём,
 * лимит снимется; если нет, значит механизм ядра воспроизведён полностью и на
 * этом железе он просто не работает.
 */
static int fan_count_trigger(void)
{
	u8 fan_data[4] = {};
	int ret;

	ret = hp_gm_query(HPWMI_FAN_COUNT_GET_QUERY, fan_data, sizeof(u8),
			  sizeof(fan_data));
	if (ret)
		return ret;

	pr_info(GUARD_NAME ": вентиляторов по данным EC: %u\n", fan_data[0]);
	return 0;
}

/* Применить и убедиться перечитыванием, что прошивка действительно согласилась. */
static int tgp_apply(bool on)
{
	struct gpu_power_modes cur;
	int ret, attempt;

	if (on) {
		/* Порядок как в upstream: сначала обращение к вентиляторам. */
		ret = fan_count_trigger();
		if (ret)
			pr_warn(GUARD_NAME ": команда 0x10 не принята (%d), продолжаю\n", ret);
	}

	if (on && thermal_profile) {
		ret = thermal_profile_set((u8)min(thermal_profile, 0xFFu));
		if (ret)
			pr_warn(GUARD_NAME ": тепловой профиль 0x%x не принят (%d), продолжаю\n",
				thermal_profile, ret);
		else
			pr_info(GUARD_NAME ": тепловой профиль 0x%x отправлен (NPCF.MODE)\n",
				thermal_profile);
	}

	ret = gpu_modes_read(&cur);
	if (ret) {
		pr_err(GUARD_NAME ": не удалось прочитать флаги перед записью\n");
		return ret;
	}

	for (attempt = 1; attempt <= APPLY_RETRIES; attempt++) {
		ret = gpu_modes_write(on, &cur);
		if (ret)
			return ret;

		msleep(APPLY_SETTLE_MS);

		ret = gpu_modes_read(&cur);
		if (ret)
			return ret;

		if (cur.ctgp == (on ? 1 : 0) && cur.dtgp == (on ? 1 : 0)) {
			guard.verified = true;
			pr_info(GUARD_NAME ": флаги применены: ctgp=%u dtgp=%u (попытка %d)\n",
				cur.ctgp, cur.dtgp, attempt);
			return 0;
		}

		pr_warn(GUARD_NAME ": флаги не прижились: ctgp=%u dtgp=%u (попытка %d из %d)\n",
			cur.ctgp, cur.dtgp, attempt, APPLY_RETRIES);
	}

	guard.verified = false;
	pr_err(GUARD_NAME ": прошивка не приняла запись за %d попыток\n", APPLY_RETRIES);
	return -EIO;
}

static unsigned long beat_age_ms(void)
{
	return jiffies_to_msecs(jiffies - READ_ONCE(guard.last_beat));
}

static unsigned int timeout_clamped(void)
{
	return clamp(timeout_ms, TIMEOUT_MS_MIN, TIMEOUT_MS_MAX);
}

/* Снять разгон. Вызывается под guard.lock. */
static void disarm_locked(const char *why)
{
	if (!guard.armed)
		return;

	tgp_apply(false);
	guard.armed = false;
	pr_warn(GUARD_NAME ": разгон снят (%s)\n", why);
}

static void watchdog_fn(struct work_struct *work)
{
	unsigned int tmo = timeout_clamped();

	mutex_lock(&guard.lock);
	if (guard.armed && beat_age_ms() > tmo) {
		guard.trips++;
		disarm_locked("сигнал пропал");
	}
	mutex_unlock(&guard.lock);

	/* Проверяем вдвое чаще таймаута, чтобы реакция не запаздывала на период. */
	schedule_delayed_work(&guard.watchdog, msecs_to_jiffies(tmo / 2));
}

static ssize_t heartbeat_store(struct kobject *kobj, struct kobj_attribute *attr,
			       const char *buf, size_t count)
{
	WRITE_ONCE(guard.last_beat, jiffies);
	return count;
}

static ssize_t armed_show(struct kobject *kobj, struct kobj_attribute *attr,
			  char *buf)
{
	ssize_t ret;

	mutex_lock(&guard.lock);
	ret = sysfs_emit(buf, "%d\n", guard.armed ? 1 : 0);
	mutex_unlock(&guard.lock);
	return ret;
}

static ssize_t armed_store(struct kobject *kobj, struct kobj_attribute *attr,
			   const char *buf, size_t count)
{
	unsigned int tmo = timeout_clamped();
	bool want;
	int ret;

	ret = kstrtobool(buf, &want);
	if (ret)
		return ret;

	mutex_lock(&guard.lock);
	if (!want) {
		disarm_locked("запрошено через sysfs");
		ret = count;
		goto out;
	}

	/* Взводить без живого надзирателя нельзя: иначе разгон снова окажется
	 * без присмотра, ровно как в реализации, от которой мы уходим. */
	if (beat_age_ms() > tmo) {
		pr_err(GUARD_NAME ": отказ: сигнал устарел (%lu мс > %u мс), надзиратель не запущен\n",
		       beat_age_ms(), tmo);
		ret = -EAGAIN;
		goto out;
	}

	if (!guard.armed) {
		ret = tgp_apply(true);
		if (ret)
			goto out;
		guard.armed = true;
		pr_info(GUARD_NAME ": разгон взведён, таймаут %u мс\n", tmo);
	}
	ret = count;
out:
	mutex_unlock(&guard.lock);
	return ret;
}

static ssize_t state_show(struct kobject *kobj, struct kobj_attribute *attr,
			  char *buf)
{
	ssize_t ret;

	mutex_lock(&guard.lock);
	ret = sysfs_emit(buf,
			 "armed=%d beat_age_ms=%lu timeout_ms=%u trips=%llu verified=%d\n",
			 guard.armed ? 1 : 0, beat_age_ms(), timeout_clamped(),
			 guard.trips, guard.verified ? 1 : 0);
	mutex_unlock(&guard.lock);
	return ret;
}

/* Что прошивка думает о флагах прямо сейчас. Только чтение. */
static ssize_t gpu_modes_show(struct kobject *kobj, struct kobj_attribute *attr,
			      char *buf)
{
	struct gpu_power_modes m;
	int ret;

	ret = gpu_modes_read(&m);
	if (ret)
		return ret;

	return sysfs_emit(buf, "ctgp=%u dtgp=%u dstate=%u\n", m.ctgp, m.dtgp, m.dstate);
}

static struct kobj_attribute heartbeat_attr = __ATTR_WO(heartbeat);
static struct kobj_attribute armed_attr = __ATTR_RW(armed);
static struct kobj_attribute state_attr = __ATTR_RO(state);
static struct kobj_attribute gpu_modes_attr = __ATTR_RO(gpu_modes);

static struct attribute *guard_attrs[] = {
	&heartbeat_attr.attr,
	&armed_attr.attr,
	&state_attr.attr,
	&gpu_modes_attr.attr,
	NULL,
};
ATTRIBUTE_GROUPS(guard);

static int board_is_supported(void)
{
	const char *board = dmi_get_system_info(DMI_BOARD_NAME);
	const char *product = dmi_get_system_info(DMI_PRODUCT_NAME);

	if (board && !strcmp(board, SUPPORTED_BOARD) &&
	    product && !strcmp(product, SUPPORTED_PRODUCT))
		return 0;

	if (!force_unsupported) {
		pr_err(GUARD_NAME ": плата %s / %s не проверена, загрузка отменена (force_unsupported=1 на свой риск)\n",
		       board ?: "неизвестно", product ?: "неизвестно");
		return -ENODEV;
	}

	pr_warn(GUARD_NAME ": ОПАСНО: плата %s / %s не проверена\n",
		board ?: "неизвестно", product ?: "неизвестно");
	return 0;
}

/*
 * Снятие флагов при выключении. Без этого при `poweroff` модуль не выгружается,
 * guard_exit() не зовётся, и CTGP/DTGP уходят в S5 взведёнными. Прошивка держит
 * ПРЕДЕЛ, а не последнее показание ваттметра, поэтому «в простое было 6 Вт» ни о
 * чём не говорит. Вместе с ACPI XHC4, который остаётся под питанием в S5 и
 * способен удержать неполный soft-off, это даёт 175 Вт на батарее в закрытой
 * сумке. Разбор — в docs/S5-SAFETY.md.
 *
 * Сторожевой таймер здесь не помощник: он работает через delayed_work, а на
 * выключении очередь работ может уже не провернуться. Служба systemd снимает
 * флаги своим ExecStopPost, но это путь через пользовательское пространство, и
 * он исчезает, если модуль загружен руками.
 *
 * Смотрим на саму прошивку, а не на guard.armed: опасность создают флаги, а не
 * наше представление о них. Если модуль считает себя снятым, а флаги стоят,
 * снимать всё равно надо — ровно этот случай и разбирается при загрузке.
 */
static void disarm_for_shutdown(const char *why)
{
	struct gpu_power_modes m;
	int attempt;

	for (attempt = 1; attempt <= SHUTDOWN_RETRIES; attempt++) {
		if (gpu_modes_read(&m)) {
			pr_emerg(GUARD_NAME ": флаги не читаются (%s) — состояние S5 неизвестно\n",
				 why);
			return;
		}

		/* Говорим о результате ВСЕГДА, даже когда снимать было нечего. Молчание
		 * в успешном случае делало защиту непроверяемой: в журнале выключения
		 * тишина выглядела одинаково и когда обработчик отработал, и когда он
		 * не вызвался вовсе. Для механизма безопасности это негодно. */
		if (!m.ctgp && !m.dtgp) {
			pr_info(GUARD_NAME ": флаги сняты (%s), попыток %d\n",
				why, attempt);
			return;
		}

		if (attempt == 1)
			pr_info(GUARD_NAME ": снимаю разгон (%s): ctgp=%u dtgp=%u\n",
				why, m.ctgp, m.dtgp);

		gpu_modes_write(false, &m);
		msleep(APPLY_SETTLE_MS);
	}

	pr_emerg(GUARD_NAME ": флаги НЕ сняты (%s) — разгон может уйти в S5\n", why);
}

/*
 * Уведомление вызывается в контексте процесса из блокирующей цепочки, поэтому
 * спать и брать мьютекс здесь можно. Пользовательское пространство к этому
 * моменту уже остановлено, так что надзиратель не сможет взвести разгон обратно.
 * NOTIFY_DONE, а не NOTIFY_OK: мы не претендуем на завершение цепочки.
 */
static int guard_reboot_notify(struct notifier_block *nb, unsigned long action,
			       void *data)
{
	mutex_lock(&guard.lock);
	guard.armed = false;
	disarm_for_shutdown("выключение");
	mutex_unlock(&guard.lock);

	return NOTIFY_DONE;
}

static struct notifier_block guard_reboot_nb = {
	.notifier_call = guard_reboot_notify,
};

static int __init guard_init(void)
{
	int ret;

	ret = board_is_supported();
	if (ret)
		return ret;

	mutex_init(&guard.lock);
	guard.last_beat = jiffies - msecs_to_jiffies(TIMEOUT_MS_MAX);  /* заведомо просрочен */

	guard.kobj = kobject_create_and_add(GUARD_NAME, kernel_kobj);
	if (!guard.kobj)
		return -ENOMEM;

	ret = sysfs_create_groups(guard.kobj, guard_groups);
	if (ret) {
		kobject_put(guard.kobj);
		return ret;
	}

	/* Регистрируем до того, как что-либо сможет взвести разгон: иначе окно между
	 * взводом и регистрацией остаётся без защиты от выключения. */
	ret = register_reboot_notifier(&guard_reboot_nb);
	if (ret) {
		pr_err(GUARD_NAME ": уведомление о выключении не зарегистрировано: %d\n",
		       ret);
		sysfs_remove_groups(guard.kobj, guard_groups);
		kobject_put(guard.kobj);
		return ret;
	}
	guard.reboot_nb_registered = true;

	/* Приводим флаги в известное состояние, и заодно печатаем их: это единственный
	 * доступный признак того, чем закончилось прошлое выключение.
	 *
	 * Наблюдения по журналам загрузок:
	 *
	 *   2026-08-17 19:50   ctgp=0 dtgp=0   разгон ещё не работал, взводить нечем
	 *   2026-08-21 16:17   ctgp=1 dtgp=1   \
	 *   2026-08-24 01:02   ctgp=1 dtgp=1    | выключения со сломанной ловушкой
	 *   2026-08-25 15:50   ctgp=1 dtgp=1    | надзирателя (см. omen-tgp-supervisor)
	 *   2026-08-25 16:10   ctgp=1 dtgp=1    |
	 *   2026-08-25 16:25   ctgp=1 dtgp=1   /
	 *   2026-08-25 17:09   ctgp=0 dtgp=0   первое выключение после починки
	 *
	 * То есть разгон ДЕЙСТВИТЕЛЬНО доживал до следующего включения, всю неделю, и
	 * причиной была ловушка: служба не умирала по SIGTERM, systemd добивал её
	 * SIGKILL через 90 секунд, и флаги снимались в последнюю секунду выключения.
	 * После починки они снимаются в начале, и единиц больше нет.
	 *
	 * Чего мы НЕ знаем: почему запись нуля за секунду до конца не держалась. Журнал
	 * показывал `флаги применены: ctgp=0 dtgp=0` с подтверждающим чтением — то есть
	 * прошивка нуль принимала. Правдоподобная догадка: nvidia-powerd ещё жив и
	 * пересогласовывает бюджет, но это догадка, а не установленный факт.
	 *
	 * Пока держим так: единицы здесь — плохой признак, повод смотреть выключение.
	 * Гасить всё равно надо, разгон без сторожа держаться не должен. */
	{
		struct gpu_power_modes m;

		if (!gpu_modes_read(&m)) {
			pr_info(GUARD_NAME ": флаги при загрузке: ctgp=%u dtgp=%u dstate=%u\n",
				m.ctgp, m.dtgp, m.dstate);
			if (m.ctgp || m.dtgp) {
				pr_warn(GUARD_NAME ": разгон дожил до включения — снимаю; посмотри, чем закончилось прошлое выключение\n");
				gpu_modes_write(false, &m);
			}
		} else {
			pr_warn(GUARD_NAME ": флаги при загрузке прочитать не удалось\n");
		}
	}

	INIT_DELAYED_WORK(&guard.watchdog, watchdog_fn);
	schedule_delayed_work(&guard.watchdog,
			      msecs_to_jiffies(timeout_clamped() / 2));

	pr_info(GUARD_NAME ": загружен, этап 5 — 0x10 + профиль 0x%x + CTGP/DTGP; таймаут %u мс, снятие при выключении включено\n",
		thermal_profile, timeout_clamped());
	return 0;
}

static void __exit guard_exit(void)
{
	if (guard.reboot_nb_registered) {
		unregister_reboot_notifier(&guard_reboot_nb);
		guard.reboot_nb_registered = false;
	}

	cancel_delayed_work_sync(&guard.watchdog);

	mutex_lock(&guard.lock);
	guard.armed = false;
	/* Тем же путём, что и при выключении: смотрим на прошивку, а не на armed. */
	disarm_for_shutdown("выгрузка модуля");
	mutex_unlock(&guard.lock);

	sysfs_remove_groups(guard.kobj, guard_groups);
	kobject_put(guard.kobj);
	pr_info(GUARD_NAME ": выгружен\n");
}

module_init(guard_init);
module_exit(guard_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Sergey Armodin <dolph-in@yandex.ru>");
MODULE_VERSION("0.1.0");
MODULE_DESCRIPTION("Сторож для снятия лимита мощности GPU на HP OMEN MAX 16 (8D87)");
