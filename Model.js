// Pure date, format and event math for the bar label and the calendar panel.
// Everything here is locale- and Qt-free so it can be unit tested under node
// (tests/test_model.mjs); the QML owns month/weekday naming through
// Qt.locale().
//
// The clock half comes from Omarchy's built-in clock (MIT, see NOTICE.md);
// the event half below it is this plugin's own.

var MS_PER_DAY = 86400000

// Weekday indices match both JS Date.getDay() and QML's Locale.Sunday…
// Locale.Saturday, so a locale's firstDayOfWeek can be passed straight in.
var WEEKDAY_NAMES = ["sunday", "monday", "tuesday", "wednesday", "thursday", "friday", "saturday"]

// ---- Bar label formats. Right-clicking the clock walks these in order and
//      writes the result back to shell.json, so the label the bar shows and
//      the format the config stores are always the same thing.
//
// The locale-shaped time presets are each followed by their 12-hour twin, so
// the walk from a 24-hour label to the same label in AM/PM is a single right
// click rather than a lap of the ring. The ISO preset is deliberately left
// without one: ISO 8601 writes time on a 24-hour clock, so an AM/PM variant
// would contradict the only thing that format is for.
var CLOCK_FORMATS = [
  "dddd HH:mm",
  "dddd h:mm AP",
  "dddd HH:mm:ss",
  "dddd h:mm:ss AP",
  "HH:mm",
  "h:mm AP",
  "ddd d MMM HH:mm",
  "ddd d MMM h:mm AP",
  "d MMMM 'W'ww yyyy",
  "yyyy-MM-dd HH:mm"
]

// Vertical bars have room for a few stacked lines and nothing else, so the
// ring stays short. AM/PM costs a fourth line, which is why only the plain
// time carries it here.
var VERTICAL_CLOCK_FORMATS = [
  "HH\n—\nmm",
  "h\n—\nmm\nAP",
  "dd\nMMM\n'W'ww\n''yy",
  "HH\nmm"
]

// Whether a format prints seconds, so the widget can tick once a second only
// for the formats that show them. Quoted literals go first: the s in a 'Sat'
// is text rather than a token, and an opening quote with no closing one runs
// to the end of the format the way Qt reads it.
function clockNeedsSeconds(format) {
  var text = String(format === undefined || format === null ? "" : format)
  return /s/.test(text.replace(/'[^']*'?/g, ""))
}

function clockFormats(vertical) {
  return vertical ? VERTICAL_CLOCK_FORMATS.slice() : CLOCK_FORMATS.slice()
}

// The presets in a fixed order, plus the configured alternate and current
// format when they are something else. The order must not depend on which
// entry is current: cycling writes the result back to shell.json, and a ring
// that reshuffled itself around the current value would bounce between two
// entries instead of walking.
function clockFormatRing(configured, configuredAlt, presets) {
  var ring = []
  var candidates = (presets || []).concat([configuredAlt, configured])
  for (var i = 0; i < candidates.length; i++) {
    var format = String(candidates[i] === undefined || candidates[i] === null ? "" : candidates[i])
    if (format === "" || ring.indexOf(format) !== -1) continue
    ring.push(format)
  }
  return ring.length > 0 ? ring : ["HH:mm"]
}

// Next entry after `current`. An unknown current format (a hand-written one
// that is not in the ring) starts the walk at the top.
function nextClockFormat(ring, current) {
  if (!ring || ring.length === 0) return ""
  var index = ring.indexOf(String(current === undefined || current === null ? "" : current))
  return ring[(index + 1) % ring.length]
}

// Two-digit ISO week, substituted into a format's 'ww' token before Qt
// formats it -- Qt has no ISO week specifier of its own.
function isoWeekLiteral(year, month, day) {
  return pad2(isoWeek(year, month, day))
}

function pad2(value) {
  var n = Number(value)
  return (n < 10 ? "0" : "") + n
}

// Stable "yyyy-MM-dd" identity for a day, so a grid cell can be compared
// against today without dragging Date objects through bindings.
function dateKey(year, month, day) {
  return year + "-" + pad2(Number(month) + 1) + "-" + pad2(day)
}

function keyForDate(date) {
  return dateKey(date.getFullYear(), date.getMonth(), date.getDate())
}

function coerceWeekStart(value) {
  if (value === undefined || value === null) return null
  if (typeof value === "number")
    return isFinite(value) ? ((Math.round(value) % 7) + 7) % 7 : null

  var text = String(value).replace(/^\s+|\s+$/g, "").toLowerCase()
  if (text === "") return null

  for (var i = 0; i < WEEKDAY_NAMES.length; i++)
    if (WEEKDAY_NAMES[i] === text || WEEKDAY_NAMES[i].substr(0, 3) === text) return i

  var parsed = parseInt(text, 10)
  return isFinite(parsed) ? ((parsed % 7) + 7) % 7 : null
}

// Configured week start, falling back to the locale's own first day when
// the setting is missing or nonsense.
function normalizedWeekStart(value, fallback) {
  var configured = coerceWeekStart(value)
  if (configured !== null) return configured
  var fallbackStart = coerceWeekStart(fallback)
  return fallbackStart === null ? 1 : fallbackStart
}

function weekStartSettingName(index) {
  return WEEKDAY_NAMES[normalizedWeekStart(index, 1)]
}

// The toggle flips between the two conventions people actually switch
// between. A calendar configured to any other start (Saturday, say) is
// shown as-is and lands on Monday the first time it is toggled.
function toggledWeekStart(index) {
  return normalizedWeekStart(index, 1) === 1 ? 0 : 1
}

function weekdayOrder(weekStart) {
  var start = normalizedWeekStart(weekStart, 1)
  var out = []
  for (var i = 0; i < 7; i++) out.push((start + i) % 7)
  return out
}

// ISO-8601 week number: the week owning the Thursday of that date's
// Monday-based week. Mirrors the clock widget's 'ww' format token.
function isoWeek(year, month, day) {
  var date = new Date(Date.UTC(year, month, day))
  var weekday = date.getUTCDay() || 7
  date.setUTCDate(date.getUTCDate() + 4 - weekday)
  var yearStart = new Date(Date.UTC(date.getUTCFullYear(), 0, 1))
  return Math.ceil(((date.getTime() - yearStart.getTime()) / MS_PER_DAY + 1) / 7)
}

// Always six rows of seven days. A fixed grid keeps the popup exactly the
// same height in every month, so stepping through the year never makes the
// panel jump under the pointer.
//
// Walked in UTC, where every day is 24 hours long. A local-midnight cursor has
// to be resolved by the engine in zones that start DST at 00:00 -- Chile every
// September, Cuba every March -- and V4 resolves the missing midnight backward
// onto the previous day while V8 resolves it forward, so the local walk repeats
// a date in the shell and not under the tests. A grid of civil dates never
// needed a wall clock in the first place.
function monthGrid(year, month, weekStart, todayKey) {
  var start = normalizedWeekStart(weekStart, 1)
  var leading = (new Date(Date.UTC(year, month, 1)).getUTCDay() - start + 7) % 7
  var cursor = new Date(Date.UTC(year, month, 1 - leading))
  var today = String(todayKey || "")
  var weeks = []

  for (var w = 0; w < 6; w++) {
    var days = []
    var thursday = null
    for (var d = 0; d < 7; d++) {
      var cellYear = cursor.getUTCFullYear()
      var cellMonth = cursor.getUTCMonth()
      var cellDay = cursor.getUTCDate()
      var weekday = cursor.getUTCDay()
      var key = dateKey(cellYear, cellMonth, cellDay)
      if (weekday === 4) thursday = { year: cellYear, month: cellMonth, day: cellDay }
      days.push({
        key: key,
        year: cellYear,
        month: cellMonth,
        day: cellDay,
        weekday: weekday,
        inMonth: cellMonth === month && cellYear === year,
        weekend: weekday === 0 || weekday === 6,
        today: key === today
      })
      cursor.setUTCDate(cursor.getUTCDate() + 1)
    }
    // Number every row by the ISO week owning its Thursday. That is the
    // definition itself for Monday-start weeks, and the only answer that
    // stays stable for the other starts, where a row straddles two ISO
    // weeks but shares all of Monday through Thursday with one of them.
    var anchor = thursday || days[0]
    weeks.push({
      week: isoWeek(anchor.year, anchor.month, anchor.day),
      days: days
    })
  }
  return weeks
}

// Milliseconds from nowMs to the next whole step (1000 or 60000), always in
// (0, step]. Counted on the epoch clock: local wall time repeats an hour when
// daylight saving ends, and a whole local minute starts on a whole epoch one.
function msUntilNextTick(nowMs, step) {
  return step - nowMs % step
}

// UTC for the same reason as the grid: the month is read back off the date, so
// a first of the month that has no local midnight would step into the wrong one.
function stepMonth(year, month, delta) {
  var target = new Date(Date.UTC(year, Number(month) + Number(delta), 1))
  return { year: target.getUTCFullYear(), month: target.getUTCMonth() }
}


// ---- Events. The backend hands over events as JSON: timed ones carry UTC
//      ISO instants (start, end), all-day ones civil dates (startDate, and an
//      exclusive endDate). Everything the grid and agenda need is derived
//      here in local time.

var REMINDER_PRESETS = [0, 5, 10, 15, 30, 60, 120, 1440, 2880, 10080]
var REPEAT_PRESETS = ["none", "daily", "weekdays", "weekly", "monthly", "yearly"]
var MAX_DAYS_PER_EVENT = 62

function parseDateKey(key) {
  var m = /^(\d{4})-(\d{2})-(\d{2})$/.exec(String(key === undefined || key === null ? "" : key).trim())
  if (!m) return null
  var year = parseInt(m[1], 10), month = parseInt(m[2], 10) - 1, day = parseInt(m[3], 10)
  var probe = new Date(Date.UTC(year, month, day))
  if (probe.getUTCFullYear() !== year || probe.getUTCMonth() !== month || probe.getUTCDate() !== day) return null
  if (year < 1971 || year > 2200) return null
  return { year: year, month: month, day: day }
}

// Civil-date arithmetic in UTC, for the same reason monthGrid walks in UTC.
function addDaysKey(key, days) {
  var d = parseDateKey(key)
  if (!d) return ""
  var t = new Date(Date.UTC(d.year, d.month, d.day + Number(days)))
  return dateKey(t.getUTCFullYear(), t.getUTCMonth(), t.getUTCDate())
}

function daysBetweenKeys(fromKey, toKey) {
  var a = parseDateKey(fromKey), b = parseDateKey(toKey)
  if (!a || !b) return 0
  return Math.round((Date.UTC(b.year, b.month, b.day) - Date.UTC(a.year, a.month, a.day)) / MS_PER_DAY)
}

function localDateFromKey(key, hour, minute) {
  var d = parseDateKey(key)
  if (!d) return null
  return new Date(d.year, d.month, d.day, hour || 0, minute || 0, 0, 0)
}

function eventStart(event) {
  if (!event) return null
  if (event.allDay) return localDateFromKey(event.startDate)
  var t = new Date(String(event.start))
  return isNaN(t.getTime()) ? null : t
}

function eventEnd(event) {
  if (!event) return null
  if (event.allDay) return localDateFromKey(event.endDate)
  var t = new Date(String(event.end))
  return isNaN(t.getTime()) ? eventStart(event) : t
}

// Local days an event appears on, at most MAX_DAYS_PER_EVENT of them.
function eventDayKeys(event) {
  var keys = []
  var first, last
  if (event && event.allDay) {
    first = event.startDate
    last = addDaysKey(event.endDate, -1)
    if (!parseDateKey(first)) return keys
    if (!parseDateKey(last) || last < first) last = first
  } else {
    var start = eventStart(event), end = eventEnd(event)
    if (!start) return keys
    first = keyForDate(start)
    // An event ending exactly at midnight does not spill into the next day.
    last = end && end.getTime() > start.getTime() ? keyForDate(new Date(end.getTime() - 1)) : first
  }
  for (var key = first; key <= last && keys.length < MAX_DAYS_PER_EVENT; key = addDaysKey(key, 1)) keys.push(key)
  return keys
}

function compareEvents(a, b) {
  if (!!a.allDay !== !!b.allDay) return a.allDay ? -1 : 1
  var sa = eventStart(a), sb = eventStart(b)
  var da = sa ? sa.getTime() : 0, db = sb ? sb.getTime() : 0
  if (da !== db) return da - db
  return String(a.title || "").localeCompare(String(b.title || ""))
}

// { "yyyy-MM-dd": [events…] }, each day's list in agenda order.
function groupByDay(events) {
  var days = {}
  var list = events || []
  for (var i = 0; i < list.length; i++) {
    var keys = eventDayKeys(list[i])
    for (var k = 0; k < keys.length; k++) {
      if (!days[keys[k]]) days[keys[k]] = []
      days[keys[k]].push(list[i])
    }
  }
  for (var key in days) days[key].sort(compareEvents)
  return days
}

// Up to `max` distinct calendar colours for a day cell's dots.
function dayDots(dayEvents, max) {
  var colors = []
  var list = dayEvents || []
  for (var i = 0; i < list.length && colors.length < max; i++) {
    var color = /^#[0-9a-fA-F]{6}$/.test(String(list[i].color)) ? String(list[i].color) : "#4285f4"
    if (colors.indexOf(color) === -1) colors.push(color)
  }
  return colors
}

// The date range a six-week grid shows, as [from, to).
function gridRange(weeks) {
  if (!weeks || weeks.length === 0) return { from: "", to: "" }
  var lastWeek = weeks[weeks.length - 1].days
  return { from: weeks[0].days[0].key, to: addDaysKey(lastWeek[lastWeek.length - 1].key, 1) }
}

// Local wall time with its UTC offset, which the backend parses exactly.
function isoLocal(date) {
  var offset = -date.getTimezoneOffset()
  var sign = offset >= 0 ? "+" : "-"
  var abs = Math.abs(offset)
  return dateKey(date.getFullYear(), date.getMonth(), date.getDate()) + "T" + pad2(date.getHours()) + ":" +
    pad2(date.getMinutes()) + ":00" + sign + pad2(Math.floor(abs / 60)) + ":" + pad2(abs % 60)
}

// "9", "09", "9:30", "09.30", "0930" → { hour, minute }; null when invalid.
function parseTime(text) {
  var t = String(text === undefined || text === null ? "" : text).trim()
  var m = /^(\d{1,2})(?:[:.](\d{2}))?$/.exec(t) || /^(\d{2})(\d{2})$/.exec(t)
  if (!m) return null
  var hour = parseInt(m[1], 10), minute = m[2] === undefined ? 0 : parseInt(m[2], 10)
  if (hour > 23 || minute > 59) return null
  return { hour: hour, minute: minute }
}

function formatTime24(date) {
  return pad2(date.getHours()) + ":" + pad2(date.getMinutes())
}

// Where a new event starts: the next whole hour today, nine o'clock on
// any other day, one hour long.
function defaultTimes(dayKey, now) {
  var today = keyForDate(now)
  var hour = 9
  if (dayKey === today) hour = Math.min(23, now.getHours() + 1)
  return { startTime: pad2(hour) + ":00", endTime: pad2(Math.min(23, hour + 1)) + (hour === 23 ? ":59" : ":00") }
}

function newForm(dayKey, now, calendarRef) {
  var times = defaultTimes(dayKey, now)
  return {
    title: "", allDay: false, date: dayKey, endDate: dayKey,
    startTime: times.startTime, endTime: times.endTime,
    reminder: "default", customMinutes: [], repeat: "none",
    location: "", description: "",
    account: calendarRef ? calendarRef.account : "", calendar: calendarRef ? calendarRef.id : "",
    id: "", scope: "instance", recurring: false
  }
}

function formFromEvent(event) {
  var start = eventStart(event) || new Date()
  var end = eventEnd(event) || start
  var reminders = event.reminders || { useDefault: true, minutes: [] }
  var minutes = reminders.minutes || []
  var reminder = reminders.useDefault ? "default" : (minutes.length === 0 ? "none"
    : (minutes.length === 1 ? String(minutes[0]) : "custom"))
  return {
    title: String(event.title || ""),
    allDay: !!event.allDay,
    date: event.allDay ? String(event.startDate) : keyForDate(start),
    endDate: event.allDay ? addDaysKey(event.endDate, -1) : keyForDate(end),
    startTime: event.allDay ? "09:00" : formatTime24(start),
    endTime: event.allDay ? "10:00" : formatTime24(end),
    reminder: reminder, customMinutes: minutes.slice(),
    repeat: String(event.repeat || "none"),
    location: String(event.location || ""), description: String(event.description || ""),
    account: String(event.account || ""), calendar: String(event.calendar || ""),
    id: String(event.id || ""), scope: "instance", recurring: !!event.recurring
  }
}

function remindersFromForm(form) {
  if (form.reminder === "default") return { useDefault: true, minutes: [] }
  if (form.reminder === "none") return { useDefault: false, minutes: [] }
  if (form.reminder === "custom") return { useDefault: false, minutes: (form.customMinutes || []).slice() }
  var n = parseInt(form.reminder, 10)
  return { useDefault: false, minutes: isFinite(n) && n >= 0 ? [n] : [] }
}

// The backend's JSON for a form, or { error: <i18n key> }.
function draftFromForm(form) {
  var date = parseDateKey(form.date)
  if (!date) return { error: "editor.invalidDate" }
  var draft = {
    account: form.account, calendar: form.calendar,
    title: String(form.title || "").trim(),
    description: String(form.description || ""),
    location: String(form.location || "").trim(),
    allDay: !!form.allDay,
    reminders: remindersFromForm(form),
    repeat: REPEAT_PRESETS.indexOf(form.repeat) !== -1 ? form.repeat : "none"
  }
  if (form.id) { draft.id = form.id; draft.scope = form.scope === "series" ? "series" : "instance" }

  if (draft.allDay) {
    var last = form.endDate && String(form.endDate).trim() !== "" ? String(form.endDate).trim() : form.date
    if (!parseDateKey(last)) return { error: "editor.invalidDate" }
    if (last < form.date) return { error: "editor.endBeforeStart" }
    if (daysBetweenKeys(form.date, last) > 365) return { error: "editor.tooLong" }
    draft.start = form.date
    draft.end = addDaysKey(last, 1)
    return draft
  }

  var startTime = parseTime(form.startTime)
  if (!startTime) return { error: "editor.invalidStartTime" }
  var endTime = parseTime(form.endTime)
  if (!endTime) return { error: "editor.invalidEndTime" }
  var start = localDateFromKey(form.date, startTime.hour, startTime.minute)
  var end = localDateFromKey(form.date, endTime.hour, endTime.minute)
  // An end time before the start runs past midnight.
  if (end.getTime() < start.getTime()) end = localDateFromKey(addDaysKey(form.date, 1), endTime.hour, endTime.minute)
  draft.start = isoLocal(start)
  draft.end = isoLocal(end)
  return draft
}

// Splits a reminder offset into the largest whole unit, for a plural label.
function reminderUnit(minutes) {
  var n = Number(minutes)
  if (n > 0 && n % 10080 === 0) return { count: n / 10080, unit: "weeks" }
  if (n > 0 && n % 1440 === 0) return { count: n / 1440, unit: "days" }
  if (n > 0 && n % 60 === 0) return { count: n / 60, unit: "hours" }
  return { count: n, unit: "minutes" }
}

// Whole minutes since an ISO instant, or -1 when unknown.
function minutesSince(iso, nowMs) {
  if (!iso) return -1
  var t = new Date(String(iso)).getTime()
  if (isNaN(t)) return -1
  return Math.max(0, Math.floor((nowMs - t) / 60000))
}

function needsSync(lastSyncIso, nowMs, maxMinutes) {
  var age = minutesSince(lastSyncIso, nowMs)
  return age < 0 || age >= maxMinutes
}

// Only web links are opened from event data.
function safeWebUrl(url) {
  var text = String(url === undefined || url === null ? "" : url)
  return /^https:\/\/[^\s"<>]+$/.test(text) && text.length <= 2048 ? text : ""
}

if (typeof module !== "undefined") {
  module.exports = {
    msUntilNextTick: msUntilNextTick,
    dateKey: dateKey,
    keyForDate: keyForDate,
    normalizedWeekStart: normalizedWeekStart,
    weekStartSettingName: weekStartSettingName,
    toggledWeekStart: toggledWeekStart,
    weekdayOrder: weekdayOrder,
    isoWeek: isoWeek,
    monthGrid: monthGrid,
    stepMonth: stepMonth,
    clockFormats: clockFormats,
    clockNeedsSeconds: clockNeedsSeconds,
    clockFormatRing: clockFormatRing,
    nextClockFormat: nextClockFormat,
    isoWeekLiteral: isoWeekLiteral,
    parseDateKey: parseDateKey,
    addDaysKey: addDaysKey,
    daysBetweenKeys: daysBetweenKeys,
    localDateFromKey: localDateFromKey,
    eventStart: eventStart,
    eventEnd: eventEnd,
    eventDayKeys: eventDayKeys,
    compareEvents: compareEvents,
    groupByDay: groupByDay,
    dayDots: dayDots,
    gridRange: gridRange,
    isoLocal: isoLocal,
    parseTime: parseTime,
    formatTime24: formatTime24,
    defaultTimes: defaultTimes,
    newForm: newForm,
    formFromEvent: formFromEvent,
    remindersFromForm: remindersFromForm,
    draftFromForm: draftFromForm,
    reminderUnit: reminderUnit,
    minutesSince: minutesSince,
    needsSync: needsSync,
    safeWebUrl: safeWebUrl,
    REMINDER_PRESETS: REMINDER_PRESETS,
    REPEAT_PRESETS: REPEAT_PRESETS
  }
}
