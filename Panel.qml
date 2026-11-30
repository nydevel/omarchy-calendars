import QtQuick
import Quickshell
import Quickshell.Io
import qs.Commons
import qs.Commons as Commons
import qs.Ui
import "Model.js" as Model

// The calendar popup: Omarchy's month grid with each day's events marked,
// the selected day's agenda under it, and pages for an event, the editor and
// the connected accounts.
//
// All calendar work happens in the C++ backend (backend/, started through
// run.sh). This file only asks it for JSON and shows the answer. Event text
// comes from the network, so every Text here is PlainText.
Panel {
  id: root
  moduleName: "io.github.nydevel.calendars"
  ipcTarget: "io.github.nydevel.calendars"
  manageIpc: false

  property var anchorItem: null
  property var hostWidget: null
  readonly property var barIdentity: hostWidget || root

  Commons.Translations { id: strings; directory: Qt.resolvedUrl("i18n") }

  readonly property string pluginDir: decodeURIComponent(String(Qt.resolvedUrl(".")).replace(/^file:\/\//, "")).replace(/\/$/, "")
  readonly property string helperPath: pluginDir + "/run.sh"

  // ---- Settings (manifest schema; edited in Omarchy's settings panel)
  readonly property int syncMinutes: Math.max(5, Math.min(240, Math.round(Number(setting("syncMinutes", 15)) || 15)))
  readonly property bool autoPush: setting("autoPush", true) !== false
  readonly property bool notificationsEnabled: setting("notifications", true) !== false

  // ---- Clock state, as in Omarchy's clock
  property date today: new Date()
  readonly property string todayKey: Model.keyForDate(today)
  property int viewYear: today.getFullYear()
  property int viewMonth: today.getMonth()
  readonly property date viewDate: new Date(viewYear, viewMonth, 1, 12)
  readonly property bool viewingCurrentMonth: viewYear === today.getFullYear() && viewMonth === today.getMonth()
  readonly property int weekStart: Model.normalizedWeekStart(setting("weekStartDay", null), labelLocale.firstDayOfWeek)
  readonly property var labelLocale: Qt.locale(Commons.I18n.formatLocale)
  readonly property string monthYearLabel: strings.t("calendar.monthYear")
    .arg(labelLocale.standaloneMonthName(viewMonth, Locale.LongFormat))
    .arg(viewDate.toLocaleDateString(labelLocale, "yyyy"))
  readonly property string nextWeekStartLabel: labelLocale.dayName(Model.toggledWeekStart(weekStart), Locale.LongFormat)
  readonly property var weekdays: Model.weekdayOrder(weekStart)
  readonly property var weeks: Model.monthGrid(viewYear, viewMonth, weekStart, todayKey)
  readonly property var gridRange: Model.gridRange(weeks)

  property string selectedKey: todayKey
  readonly property var selectedEvents: eventsByDay[selectedKey] || []

  // ---- Backend data
  property var events: []
  property var eventsByDay: ({})
  property var calendars: []
  property var accounts: []
  property var operations: []
  property int pendingCount: 0
  property int failedCount: 0
  property string secretStore: ""
  property string googleClient: ""
  property bool statusLoaded: false
  property bool syncing: false
  property string syncError: ""
  property string lastSync: ""
  property string lastAutoRange: ""
  property real lastAutoRangeAt: 0
  property real nowMs: Date.now()

  // ---- Pages: calendar, event, editor, accounts
  property string page: "calendar"
  property var currentEvent: null
  property var form: ({})
  property string formError: ""
  property bool busy: false
  property string actionError: ""
  property string confirming: ""  // "delete" or "logout:<account>"

  property string loginState: ""  // waiting, error
  property string loginUrl: ""
  property string loginError: ""
  property var loginJob: null

  readonly property bool hasAccounts: accounts.length > 0
  readonly property var writableCalendars: calendars.filter(function(c) { return c.writable && c.enabled })

  readonly property color contentForeground: bar ? bar.foreground : Commons.Color.foreground
  readonly property string contentFontFamily: bar ? bar.fontFamily : Style.font.family
  readonly property color dim: Qt.darker(contentForeground, 1.5)
  readonly property color faint: Qt.darker(contentForeground, 1.9)

  readonly property int cellWidth: Style.space(52)
  readonly property int cellHeight: Style.space(38)
  readonly property int cellSpacing: Style.space(2)
  readonly property int weekColumnWidth: Style.space(32)
  readonly property int gutterWidth: Style.space(14)
  readonly property int railWidth: weekColumnWidth + gutterWidth + 8 * cellSpacing + 7 * cellWidth

  // A short line for the bar's tooltip: the next event today.
  readonly property string nextEventSummary: {
    var list = eventsByDay[todayKey] || []
    for (var i = 0; i < list.length; i++) {
      var ev = list[i]
      if (ev.allDay) continue
      var start = Model.eventStart(ev)
      if (start && start.getTime() >= nowMs)
        return strings.t("bar.next").arg(start.toLocaleTimeString(labelLocale, Locale.ShortFormat)).arg(titleOf(ev))
    }
    return ""
  }

  function t(key) { return strings.t(key) }
  function titleOf(ev) { return ev && String(ev.title || "") !== "" ? String(ev.title) : strings.t("event.untitled") }
  function errorText(code) { return strings.t("error." + code, strings.t("error.generic")) }

  // ---- Backend jobs. One short-lived process per request; the backend
  //      serializes writers with its own lock. Input goes over stdin.
  Component {
    id: jobComponent

    Process {
      id: job
      property var resultHandler: null
      property var progressHandler: null
      property string input: ""
      property var result: null
      property bool finished: false

      stdinEnabled: input !== ""
      stdout: SplitParser {
        onRead: function(line) {
          var value = null
          try { value = JSON.parse(line) } catch (e) { return }
          if (value && value.event) {
            if (job.progressHandler) job.progressHandler(value)
          } else {
            job.result = value
          }
        }
      }
      onStarted: if (job.input !== "") job.write(job.input + "\n")
      onExited: Qt.callLater(job.finish)

      function finish() {
        if (job.finished) return
        job.finished = true
        var r = job.result || { ok: false, error: { code: "backend", message: "No response" } }
        if (job.resultHandler) job.resultHandler(r)
        job.destroy()
      }
    }
  }

  function backend(args, input, onResult, onProgress) {
    var job = jobComponent.createObject(root, {
      command: ["sh", root.helperPath].concat(args),
      input: input ? JSON.stringify(input) : "",
      resultHandler: onResult || null,
      progressHandler: onProgress || null
    })
    job.running = true
    return job
  }

  function refreshStatus() {
    backend(["status"], null, function(r) {
      if (!r || !r.ok) return
      root.accounts = r.accounts || []
      root.operations = r.operations || []
      root.secretStore = String(r.secretStore || "")
      root.googleClient = String(r.googleClient || "")
      var latest = ""
      var error = ""
      for (var i = 0; i < root.accounts.length; i++) {
        var a = root.accounts[i]
        if (a.lastSync && (latest === "" || a.lastSync < latest)) latest = a.lastSync
        if (a.error && error === "") error = String(a.error.code)
      }
      root.lastSync = latest
      root.syncError = error
      root.statusLoaded = true
    })
  }

  property int eventsRequest: 0
  function refreshEvents() {
    var range = root.gridRange
    if (range.from === "") return
    var request = ++root.eventsRequest
    backend(["events", range.from, range.to], null, function(r) {
      if (request !== root.eventsRequest || !r || !r.ok) return
      root.events = r.events || []
      root.calendars = r.calendars || []
      root.pendingCount = r.pending || 0
      root.failedCount = r.failed || 0
      root.eventsByDay = Model.groupByDay(root.events)
      root.refreshCurrentEvent()
      // A month outside the synced window is fetched once, on demand.
      var key = range.from + "/" + range.to
      if (!r.covered && root.hasAccounts && !root.syncing &&
          (key !== root.lastAutoRange || Date.now() - root.lastAutoRangeAt > 300000)) {
        root.lastAutoRange = key
        root.lastAutoRangeAt = Date.now()
        root.sync(range)
      }
    })
  }

  function refreshCurrentEvent() {
    if (!root.currentEvent) return
    for (var i = 0; i < root.events.length; i++) {
      if (root.events[i].uid === root.currentEvent.uid) {
        root.currentEvent = root.events[i]
        return
      }
    }
    // Gone from this month's view: keep the page unless it was deleted.
    if (root.page === "event" && root.currentEvent.pending === "delete") root.page = "calendar"
  }

  function sync(range) {
    if (root.syncing) return
    root.syncing = true
    var args = ["sync"]
    if (range) args = args.concat(["--from", Model.addDaysKey(range.from, -7), "--to", Model.addDaysKey(range.to, 7)])
    backend(args, null, function(r) {
      root.syncing = false
      if (r && !r.ok && r.error && r.error.code !== "busy") root.syncError = String(r.error.code)
      root.refreshStatus()
      root.refreshEvents()
    })
  }

  function push() {
    backend(["push"], null, function(r) {
      root.refreshStatus()
      root.refreshEvents()
    })
  }

  // ---- Panel plumbing, as in Omarchy's clock
  function open() {
    refresh()
    root.controller.show()
    Qt.callLater(function() {
      if (root.opened) setCenterHoverRevealSuppressed(true)
    })
  }

  function close() {
    setCenterHoverRevealSuppressed(false)
    root.confirming = ""
    root.controller.hide()
  }

  function toggle() {
    if (root.opened) root.close()
    else root.open()
  }

  function switchPanel(direction) {
    if (root.bar && typeof root.bar.switchPanelFrom === "function")
      return root.bar.switchPanelFrom(root.barIdentity, direction)
    return false
  }

  function setCenterHoverRevealSuppressed(value) {
    if (root.bar && typeof root.bar.setCenterHoverRevealSuppressed === "function")
      root.bar.setCenterHoverRevealSuppressed(value)
    else if (root.bar && "centerHoverRevealSuppressed" in root.bar)
      root.bar.centerHoverRevealSuppressed = value
  }

  function refresh() {
    root.today = new Date()
    root.nowMs = Date.now()
    if (root.page === "editor" && root.busy) return
    root.page = "calendar"
    root.actionError = ""
    root.goToToday()
    refreshStatus()
    refreshEvents()
    if (root.hasAccounts && Model.needsSync(root.lastSync, Date.now(), 5)) sync(null)
  }

  // External hooks used by BarWidget's IPC.
  function refreshCalendar() { sync(null) }
  function calendarStatus() {
    return JSON.stringify({ accounts: root.accounts.length, pending: root.pendingCount, failed: root.failedCount,
                            lastSync: root.lastSync, error: root.syncError })
  }

  function goToToday() {
    root.viewYear = today.getFullYear()
    root.viewMonth = today.getMonth()
    root.selectedKey = root.todayKey
  }

  function moveMonth(delta) {
    var next = Model.stepMonth(viewYear, viewMonth, delta)
    root.viewYear = next.year
    root.viewMonth = next.month
    root.selectedKey = (next.year === today.getFullYear() && next.month === today.getMonth())
      ? root.todayKey : Model.dateKey(next.year, next.month, 1)
  }

  function moveYear(delta) { moveMonth(delta * 12) }

  onGridRangeChanged: refreshEvents()

  function persistSettings(values) {
    var entry = { id: root.moduleName }
    for (var existing in root.settings) if (existing !== "id") entry[existing] = root.settings[existing]
    for (var key in values) entry[key] = values[key]
    root.settings = entry
    if (root.hostWidget && "settings" in root.hostWidget) root.hostWidget.settings = entry
    if (root.bar && root.bar.shell && typeof root.bar.shell.updateEntryInline === "function")
      root.bar.shell.updateEntryInline(root.moduleName, entry)
  }

  function setWeekStart(day) {
    var next = Model.normalizedWeekStart(day, root.weekStart)
    if (next === root.weekStart) return
    persistSettings({ weekStartDay: Model.weekStartSettingName(next) })
  }

  function toggleWeekStart() { setWeekStart(Model.toggledWeekStart(root.weekStart)) }

  function weekdayLabel(weekday) {
    return String(labelLocale.dayName(weekday, Locale.ShortFormat)).toUpperCase()
  }

  // ---- Formatting
  function timeText(date) { return date.toLocaleTimeString(root.labelLocale, Locale.ShortFormat) }

  function dayTitle(key) {
    var date = Model.localDateFromKey(key, 12)
    if (!date) return ""
    if (key === root.todayKey) return strings.t("agenda.today").arg(date.toLocaleDateString(root.labelLocale, strings.t("agenda.dateFormat")))
    if (key === Model.addDaysKey(root.todayKey, 1)) return strings.t("agenda.tomorrow").arg(date.toLocaleDateString(root.labelLocale, strings.t("agenda.dateFormat")))
    return date.toLocaleDateString(root.labelLocale, strings.t("agenda.longDateFormat"))
  }

  // "09:00 – 10:00", "All day", or the span of a multi-day event.
  function whenText(ev, dayKey) {
    if (!ev) return ""
    var start = Model.eventStart(ev), end = Model.eventEnd(ev)
    if (!start) return ""
    if (ev.allDay) {
      var days = Model.daysBetweenKeys(ev.startDate, ev.endDate)
      if (days <= 1 || dayKey) return strings.t("event.allDay")
      var last = Model.localDateFromKey(Model.addDaysKey(ev.endDate, -1), 12)
      return strings.t("event.range").arg(start.toLocaleDateString(root.labelLocale, Locale.ShortFormat))
                                     .arg(last.toLocaleDateString(root.labelLocale, Locale.ShortFormat))
    }
    var sameDay = Model.keyForDate(start) === Model.keyForDate(new Date(Math.max(start.getTime(), end.getTime() - 1)))
    if (!dayKey && !sameDay)
      return strings.t("event.range").arg(start.toLocaleString(root.labelLocale, Locale.ShortFormat))
                                     .arg(end.toLocaleString(root.labelLocale, Locale.ShortFormat))
    if (end.getTime() <= start.getTime()) return timeText(start)
    return strings.t("event.range").arg(timeText(start)).arg(timeText(end))
  }

  function reminderText(minutes) {
    var n = Number(minutes)
    if (n === 0) return strings.t("reminder.atStart")
    var unit = Model.reminderUnit(n)
    return strings.tn("reminder." + unit.unit, unit.count).arg(Commons.I18n.formatNumber(unit.count))
  }

  function reminderSummary(ev) {
    if (!ev) return ""
    var list = ev.effectiveReminders || []
    if (list.length === 0) return strings.t("reminder.none")
    return list.map(function(m) { return root.reminderText(m) }).join(", ")
  }

  function syncLine() {
    if (root.loginState === "waiting") return strings.t("status.signingIn")
    if (root.syncing) return strings.t("status.syncing")
    if (root.failedCount > 0) return strings.tn("status.failed", root.failedCount).arg(Commons.I18n.formatNumber(root.failedCount))
    if (root.syncError !== "") return errorText(root.syncError)
    if (root.pendingCount > 0) return strings.tn("status.pending", root.pendingCount).arg(Commons.I18n.formatNumber(root.pendingCount))
    var age = Model.minutesSince(root.lastSync, root.nowMs)
    if (age < 0) return ""
    if (age < 1) return strings.t("status.syncedNow")
    if (age < 60) return strings.tn("status.syncedMinutes", age).arg(Commons.I18n.formatNumber(age))
    return strings.t("status.syncedAt").arg(new Date(root.lastSync).toLocaleString(root.labelLocale, Locale.ShortFormat))
  }

  function calendarFor(ev) {
    for (var i = 0; i < root.calendars.length; i++)
      if (root.calendars[i].account === ev.account && root.calendars[i].id === ev.calendar) return root.calendars[i]
    return null
  }

  function providerName(kind) {
    return strings.t("provider." + kind, kind)
  }

  // ---- Pages
  function showEvent(ev) {
    root.currentEvent = ev
    root.confirming = ""
    root.actionError = ""
    root.page = "event"
  }

  function newEvent(dayKey) {
    if (!root.hasAccounts) { showAccounts(); return }
    if (root.writableCalendars.length === 0) { root.actionError = "read_only"; return }
    var preferred = root.writableCalendars[0]
    for (var i = 0; i < root.writableCalendars.length; i++)
      if (root.writableCalendars[i].primary) { preferred = root.writableCalendars[i]; break }
    root.form = Model.newForm(dayKey || root.selectedKey, new Date(), preferred)
    root.formError = ""
    root.page = "editor"
  }

  function editEvent(ev) {
    root.form = Model.formFromEvent(ev)
    root.formError = ""
    root.page = "editor"
  }

  function showAccounts() {
    root.confirming = ""
    root.page = "accounts"
    refreshStatus()
  }

  function back() {
    root.confirming = ""
    root.formError = ""
    root.page = (root.page === "editor" && root.form.id && root.currentEvent) ? "event" : "calendar"
  }

  function setForm(key, value) {
    var next = {}
    for (var k in root.form) next[k] = root.form[k]
    next[key] = value
    root.form = next
    root.formError = ""
  }

  function saveForm() {
    if (root.busy) return
    var draft = Model.draftFromForm(root.form)
    if (draft.error) { root.formError = strings.t(draft.error); return }
    root.busy = true
    var command = root.form.id ? "update" : "create"
    backend(root.autoPush ? [command, "--push"] : [command], draft, function(r) {
      root.busy = false
      if (!r || !r.ok) { root.formError = root.errorText(r && r.error ? r.error.code : "backend"); return }
      root.selectedKey = root.form.date
      root.page = root.form.id ? "event" : "calendar"
      if (root.form.date < root.gridRange.from || root.form.date >= root.gridRange.to) {
        var d = Model.parseDateKey(root.form.date)
        if (d) { root.viewYear = d.year; root.viewMonth = d.month; root.selectedKey = root.form.date }
      }
      root.refreshEvents()
      root.refreshStatus()
    })
  }

  function deleteEvent(scope) {
    var ev = root.currentEvent
    if (!ev || root.busy) return
    root.busy = true
    root.confirming = ""
    var input = { account: ev.account, calendar: ev.calendar, id: ev.id, scope: scope }
    backend(root.autoPush ? ["delete", "--push"] : ["delete"], input, function(r) {
      root.busy = false
      if (!r || !r.ok) { root.actionError = r && r.error ? r.error.code : "backend"; return }
      root.page = "calendar"
      root.currentEvent = null
      root.refreshEvents()
      root.refreshStatus()
    })
  }

  function resolveOperation(command, operation) {
    if (!operation) return
    backend([command, operation], null, function(r) {
      if (r && r.ok && command === "retry" && root.autoPush) root.push()
      else { root.refreshEvents(); root.refreshStatus() }
    })
  }

  function startLogin(provider) {
    if (root.loginJob) return
    root.loginState = "waiting"
    root.loginUrl = ""
    root.loginError = ""
    root.loginJob = backend(["login", provider], null, function(r) {
      root.loginJob = null
      if (r && r.ok) {
        root.loginState = ""
        root.refreshStatus()
        root.refreshEvents()
      } else {
        var code = r && r.error ? String(r.error.code) : "backend"
        root.loginState = code === "login_cancelled" ? "" : "error"
        root.loginError = code
      }
    }, function(progress) {
      if (progress.event === "browser" && /^https:\/\/accounts\.google\.com\//.test(String(progress.url)))
        root.loginUrl = String(progress.url)
    })
  }

  function cancelLogin() {
    if (root.loginJob) root.loginJob.signal(15)
    root.loginState = ""
  }

  function logout(accountId) {
    root.confirming = ""
    backend(["logout", accountId], null, function(r) {
      root.refreshStatus()
      root.refreshEvents()
    })
  }

  function setCalendarEnabled(cal, enabled) {
    backend(["calendar", cal.account, cal.id, enabled ? "on" : "off"], null, function(r) {
      if (enabled) root.sync(null)
      else { root.refreshEvents(); root.refreshStatus() }
    })
  }

  function openLink(url) {
    var safe = Model.safeWebUrl(url)
    if (safe !== "") Qt.openUrlExternally(safe)
  }

  // ---- Timers
  WallClock {
    id: clock
    onDateChanged: {
      root.nowMs = Date.now()
      if (Model.keyForDate(clock.date) === String(root.todayKey)) return
      var followToday = root.viewingCurrentMonth
      root.today = clock.date
      if (followToday) root.goToToday()
    }
  }

  Timer {
    id: startup
    interval: 4000
    running: true
    onTriggered: if (root.hasAccounts) root.sync(null)
  }

  Timer {
    interval: root.syncMinutes * 60000
    repeat: true
    running: root.hasAccounts
    onTriggered: root.sync(null)
  }

  // Unsent changes are retried every two minutes while there are any.
  Timer {
    interval: 120000
    repeat: true
    running: root.autoPush && root.pendingCount > 0 && root.hasAccounts
    onTriggered: if (!root.syncing) root.push()
  }

  Timer {
    interval: 60000
    repeat: true
    running: root.notificationsEnabled && root.hasAccounts
    triggeredOnStart: true
    onTriggered: root.backend(["notify", "--locale", Commons.I18n.formatLocale], null, null)
  }

  Component.onCompleted: {
    refreshStatus()
    refreshEvents()
  }

  // ---- Shared pieces
  component Label: Text {
    textFormat: Text.PlainText
    color: root.contentForeground
    font.family: root.contentFontFamily
    font.pixelSize: Style.font.body
    elide: Text.ElideRight
  }

  component Caption: Label {
    color: root.dim
    font.pixelSize: Style.font.caption
    font.letterSpacing: 1
    font.bold: true
  }

  component ActionButton: Button {
    foreground: root.contentForeground
    fontFamily: root.contentFontFamily
    bordered: true
  }

  component IconButton: PanelActionButton {
    foreground: root.contentForeground
    fontFamily: root.contentFontFamily
  }

  // Back chevron and a page title.
  component PageHeader: Item {
    property string title: ""
    width: parent ? parent.width : 0
    height: Math.max(headerBack.height, headerTitle.implicitHeight)

    IconButton {
      id: headerBack
      anchors.left: parent.left
      anchors.leftMargin: -Style.space(8)
      anchors.verticalCenter: parent.verticalCenter
      iconText: Commons.I18n.rightToLeft ? "󰅂" : "󰅁"
      tooltipText: strings.t("common.back")
      onClicked: root.back()
    }

    Label {
      id: headerTitle
      anchors.left: headerBack.right
      anchors.right: parent.right
      anchors.leftMargin: Style.space(4)
      anchors.verticalCenter: parent.verticalCenter
      text: parent.title
      font.pixelSize: Style.font.title
      font.bold: true
    }
  }

  component DetailRow: Row {
    property string icon: ""
    property string value: ""
    property color valueColor: root.contentForeground
    property bool wrap: false
    visible: value !== ""
    width: parent ? parent.width : 0
    spacing: Style.space(12)

    Label {
      width: Style.space(20)
      text: parent.icon
      color: root.dim
      horizontalAlignment: Text.AlignHCenter
    }

    Label {
      width: parent.width - Style.space(32)
      text: parent.value
      color: parent.valueColor
      wrapMode: parent.wrap ? Text.Wrap : Text.NoWrap
      maximumLineCount: parent.wrap ? 40 : 1
    }
  }

  component FieldLabel: Caption {
    width: parent ? parent.width : 0
  }

  KeyboardPanel {
    id: panel
    anchorItem: root.anchorItem
    owner: root.barIdentity
    bar: root.bar
    open: root.opened
    centerOnBar: false
    focusTarget: panel.loadedContent
    contentWidth: panel.fittedContentWidth(Style.space(560))
    contentHeight: panel.fittedContentHeight(panel.loadedContentHeight)

    content: PanelKeyCatcher {
      id: keyCatcher
      implicitHeight: pageColumn.implicitHeight
      anchors.fill: parent
      blocked: root.page === "editor"
      onMoveRequested: function(dx, dy) {
        if (root.page !== "calendar") return
        if (dx !== 0) root.moveMonth(dx)
        if (dy !== 0) root.moveYear(dy)
      }
      onActivateRequested: if (root.page === "calendar") root.goToToday()
      onCloseRequested: {
        if (root.confirming !== "") root.confirming = ""
        else if (root.page !== "calendar") root.back()
        else root.close()
      }
      onTabRequested: function(direction) { root.switchPanel(direction) }
      onTextKey: function(t) {
        if (root.page !== "calendar") return
        if (t === "[") root.moveMonth(-1)
        else if (t === "]") root.moveMonth(1)
        else if (t === "{") root.moveYear(-1)
        else if (t === "}") root.moveYear(1)
        else if (t === "t" || t === "T") root.goToToday()
        else if (t === "w" || t === "W") root.toggleWeekStart()
        else if (t === "n" || t === "N") root.newEvent(root.selectedKey)
        else if (t === "s" || t === "S") root.sync(null)
        else if (t === "a" || t === "A") root.showAccounts()
      }

      Flickable {
        id: scroller
        anchors.fill: parent
        contentWidth: pageColumn.width
        contentHeight: pageColumn.implicitHeight
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        interactive: contentHeight > height || contentWidth > width

        Column {
          id: pageColumn
          width: Math.max(scroller.width, root.railWidth)

          Loader {
            width: parent.width
            sourceComponent: root.page === "event" ? eventPage
              : root.page === "editor" ? editorPage
              : root.page === "accounts" ? accountsPage
              : calendarPage
          }
        }
      }
    }
  }

  // ==== Calendar page: hero, year rail, toolbar, grid, month stepper, agenda
  Component {
    id: calendarPage

    Column {
      spacing: Style.space(8)

      Item {
        width: parent.width
        height: heroRow.height

        Row {
          id: heroRow
          anchors.horizontalCenter: parent.horizontalCenter
          spacing: Style.space(22)

          Text {
            anchors.baseline: heroDate.baseline
            text: "󰃭"
            color: heroMouse.containsMouse ? Style.hoverStateColor(root.contentForeground, Commons.Color.accent) : root.contentForeground
            font.family: root.contentFontFamily
            font.pixelSize: 48
          }

          Text {
            id: heroDate
            textFormat: Text.PlainText
            anchors.verticalCenter: parent.verticalCenter
            text: root.today.toLocaleDateString(root.labelLocale, strings.t("calendar.heroFormat"))
            color: heroMouse.containsMouse ? Style.hoverStateColor(root.contentForeground, Commons.Color.accent) : root.contentForeground
            font.family: root.contentFontFamily
            font.pixelSize: 52
            font.bold: true
          }
        }

        MouseArea {
          id: heroMouse
          x: heroRow.x
          y: heroRow.y
          width: heroRow.width
          height: heroRow.height
          enabled: !root.viewingCurrentMonth || root.selectedKey !== root.todayKey
          hoverEnabled: enabled
          cursorShape: Qt.PointingHandCursor
          onClicked: root.goToToday()

          PanelToolTip {
            visible: heroMouse.containsMouse
            text: strings.t("calendar.backToToday")
            fontFamily: root.contentFontFamily
          }
        }
      }

      // Toolbar: sync state on the left, actions on the right.
      Item {
        width: parent.width
        height: toolbar.height + Style.space(8)

        Item {
          id: toolbar
          y: Style.space(8)
          anchors.horizontalCenter: parent.horizontalCenter
          width: root.railWidth
          height: Math.max(statusText.implicitHeight, actions.height)

          Label {
            id: statusText
            anchors.left: parent.left
            anchors.right: actions.left
            anchors.rightMargin: Style.space(8)
            anchors.verticalCenter: parent.verticalCenter
            text: root.hasAccounts ? root.syncLine() : ""
            color: (root.failedCount > 0 || root.syncError !== "") && !root.syncing ? Commons.Color.urgent : root.dim
            font.pixelSize: Style.font.bodySmall
          }

          Row {
            id: actions
            anchors.right: parent.right
            anchors.rightMargin: -Style.space(8)
            anchors.verticalCenter: parent.verticalCenter
            spacing: Style.space(2)

            IconButton {
              iconText: "󰐕"
              tooltipText: strings.t("action.newEvent")
              visible: root.hasAccounts
              onClicked: root.newEvent(root.selectedKey)
            }

            IconButton {
              iconText: root.syncing ? "󰦖" : "󰑐"
              tooltipText: strings.t("action.sync")
              visible: root.hasAccounts
              enabled: !root.syncing
              onClicked: root.sync(null)
            }

            IconButton {
              iconText: "󰒓"
              tooltipText: strings.t("action.accounts")
              onClicked: root.showAccounts()
            }
          }
        }
      }

      // Month grid with up to three calendar-coloured dots per day.
      Item {
        width: parent.width
        height: gridColumn.y + gridColumn.height

        WheelHandler {
          onWheel: function(event) {
            if (event.angleDelta.y === 0) return
            root.moveMonth(event.angleDelta.y > 0 ? -1 : 1)
          }
        }

        Column {
          id: gridColumn
          y: Style.space(6)
          anchors.horizontalCenter: parent.horizontalCenter
          spacing: Style.space(3)

          Row {
            id: headerRow
            spacing: root.cellSpacing

            Rectangle {
              width: root.weekColumnWidth
              height: Style.space(16)
              radius: Style.cornerRadius
              color: weekStartMouse.containsMouse ? Style.hoverFillFor(root.contentForeground, Commons.Color.accent) : "transparent"

              Label {
                anchors.centerIn: parent
                text: strings.t("calendar.weekShort")
                color: weekStartMouse.containsMouse ? Style.hoverStateColor(root.contentForeground, Commons.Color.accent) : root.faint
                font.pixelSize: Style.font.caption
                font.letterSpacing: 1
                font.bold: true
              }

              MouseArea {
                id: weekStartMouse
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: root.toggleWeekStart()
              }

              PanelToolTip {
                visible: weekStartMouse.containsMouse
                text: strings.t("calendar.startWeeksOn").arg(root.nextWeekStartLabel)
                fontFamily: root.contentFontFamily
              }
            }

            Item { width: root.gutterWidth; height: Style.space(16) }

            Repeater {
              model: root.weekdays

              Label {
                required property var modelData
                width: root.cellWidth
                height: Style.space(16)
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
                text: root.weekdayLabel(modelData)
                color: root.dim
                font.pixelSize: Style.font.caption
                font.letterSpacing: 1
                font.bold: true
              }
            }
          }

          Repeater {
            model: root.weeks

            Row {
              required property var modelData
              spacing: root.cellSpacing

              Label {
                width: root.weekColumnWidth
                height: root.cellHeight
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
                text: Commons.I18n.formatNumber(modelData.week)
                color: root.faint
                font.pixelSize: Style.font.caption
              }

              Item { width: root.gutterWidth; height: root.cellHeight }

              Repeater {
                model: modelData.days

                Rectangle {
                  id: cell
                  required property var modelData
                  readonly property bool selected: modelData.key === root.selectedKey
                  readonly property var dots: Model.dayDots(root.eventsByDay[modelData.key], 3)

                  width: root.cellWidth
                  height: root.cellHeight
                  radius: Style.cornerRadius
                  color: cell.selected ? Style.selectionFillFor(root.contentForeground, Commons.Color.accent)
                    : (cellMouse.containsMouse ? Style.hoverFillFor(root.contentForeground, Commons.Color.accent) : "transparent")
                  border.width: modelData.today ? Style.spacing.hairline : 0
                  border.color: Style.normalBorderFor(root.contentForeground, Commons.Color.accent)

                  Label {
                    anchors.horizontalCenter: parent.horizontalCenter
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.verticalCenterOffset: cell.dots.length > 0 ? -Style.space(4) : 0
                    text: Commons.I18n.formatNumber(cell.modelData.day)
                    color: cell.modelData.inMonth
                      ? (cell.modelData.weekend ? Qt.darker(root.contentForeground, 1.45) : root.contentForeground)
                      : Qt.darker(root.contentForeground, 2.2)
                    font.bold: cell.modelData.today
                  }

                  Row {
                    anchors.horizontalCenter: parent.horizontalCenter
                    anchors.bottom: parent.bottom
                    anchors.bottomMargin: Style.space(5)
                    spacing: Style.space(3)
                    opacity: cell.modelData.inMonth ? 1 : 0.5

                    Repeater {
                      model: cell.dots

                      Rectangle {
                        required property var modelData
                        width: Style.space(5)
                        height: width
                        radius: width / 2
                        color: modelData
                      }
                    }
                  }

                  MouseArea {
                    id: cellMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: root.selectedKey = cell.modelData.key
                    onDoubleClicked: root.newEvent(cell.modelData.key)
                  }
                }
              }
            }
          }
        }

        Rectangle {
          readonly property real gutterOffset: root.weekColumnWidth + root.cellSpacing + Math.round((root.gutterWidth - width) / 2)
          x: LayoutMirroring.enabled ? gridColumn.x + gridColumn.width - gutterOffset - width : gridColumn.x + gutterOffset
          y: gridColumn.y + headerRow.height + gridColumn.spacing
          width: Style.spacing.hairline
          height: gridColumn.height - headerRow.height - gridColumn.spacing
          color: root.contentForeground
          opacity: 0.1
        }
      }

      // Month stepper.
      Item {
        width: parent.width
        height: monthNav.height

        Item {
          id: monthNav
          anchors.horizontalCenter: parent.horizontalCenter
          width: root.railWidth
          height: monthLabel.implicitHeight + Style.space(10)

          Label {
            id: monthLabel
            anchors.centerIn: parent
            width: Style.space(160)
            horizontalAlignment: Text.AlignHCenter
            text: root.monthYearLabel.toUpperCase()
            color: Qt.darker(root.contentForeground, 1.4)
            font.letterSpacing: 1
          }

          IconButton {
            anchors.left: parent.left
            anchors.leftMargin: -Style.space(8)
            anchors.verticalCenter: parent.verticalCenter
            iconText: Commons.I18n.rightToLeft ? "󰅂" : "󰅁"
            tooltipText: strings.t("calendar.previousMonth")
            onClicked: root.moveMonth(-1)
          }

          IconButton {
            anchors.right: parent.right
            anchors.rightMargin: -Style.space(8)
            anchors.verticalCenter: parent.verticalCenter
            iconText: Commons.I18n.rightToLeft ? "󰅁" : "󰅂"
            tooltipText: strings.t("calendar.nextMonth")
            onClicked: root.moveMonth(1)
          }
        }
      }

      // Agenda for the selected day.
      Item {
        width: parent.width
        height: agenda.height + Style.space(6)

        Column {
          id: agenda
          anchors.horizontalCenter: parent.horizontalCenter
          width: root.railWidth
          spacing: Style.space(4)

          Rectangle {
            width: parent.width
            height: Style.spacing.hairline
            color: root.contentForeground
            opacity: 0.1
          }

          Item { width: 1; height: Style.space(4) }

          Item {
            width: parent.width
            height: agendaTitle.implicitHeight

            Caption {
              id: agendaTitle
              anchors.left: parent.left
              anchors.right: agendaCount.left
              text: root.dayTitle(root.selectedKey).toUpperCase()
            }

            Caption {
              id: agendaCount
              anchors.right: parent.right
              visible: root.selectedEvents.length > 0
              text: strings.tn("agenda.count", root.selectedEvents.length).arg(Commons.I18n.formatNumber(root.selectedEvents.length))
              font.bold: false
            }
          }

          Label {
            visible: root.actionError !== ""
            width: parent.width
            wrapMode: Text.Wrap
            text: root.errorText(root.actionError)
            color: Commons.Color.urgent
            font.pixelSize: Style.font.bodySmall
          }

          // Nothing connected yet.
          Column {
            visible: root.statusLoaded && !root.hasAccounts
            width: parent.width
            spacing: Style.space(8)
            topPadding: Style.space(6)

            Label {
              width: parent.width
              wrapMode: Text.Wrap
              text: strings.t("agenda.noAccounts")
              color: root.dim
            }

            ActionButton {
              text: strings.t("accounts.connect")
              iconText: "󰐕"
              onClicked: root.showAccounts()
            }
          }

          Label {
            visible: root.hasAccounts && root.selectedEvents.length === 0
            width: parent.width
            topPadding: Style.space(4)
            bottomPadding: Style.space(4)
            text: strings.t("agenda.empty")
            color: root.faint
          }

          Repeater {
            model: root.selectedEvents

            Rectangle {
              id: row
              required property var modelData
              readonly property bool past: {
                var end = Model.eventEnd(modelData)
                return end !== null && end.getTime() < root.nowMs
              }

              width: agenda.width
              height: rowContent.implicitHeight + Style.space(12)
              radius: Style.cornerRadius
              color: rowMouse.containsMouse ? Style.hoverFillFor(root.contentForeground, Commons.Color.accent) : "transparent"

              Rectangle {
                id: colorBar
                x: Style.space(6)
                anchors.verticalCenter: parent.verticalCenter
                width: Style.space(4)
                height: parent.height - Style.space(12)
                radius: Style.cornerRadius > 0 ? width / 2 : 0
                color: /^#[0-9a-fA-F]{6}$/.test(String(row.modelData.color)) ? row.modelData.color : Commons.Color.accent
                opacity: row.past ? 0.45 : 1
              }

              Row {
                id: rowContent
                anchors.left: colorBar.right
                anchors.right: badge.left
                anchors.leftMargin: Style.space(10)
                anchors.rightMargin: Style.space(6)
                anchors.verticalCenter: parent.verticalCenter
                spacing: Style.space(12)

                Label {
                  width: Style.space(118)
                  text: root.whenText(row.modelData, root.selectedKey)
                  color: row.past ? root.faint : root.dim
                  font.pixelSize: Style.font.bodySmall
                  font.strikeout: row.modelData.pending === "delete"
                }

                Column {
                  width: parent.width - Style.space(130)

                  Label {
                    width: parent.width
                    text: root.titleOf(row.modelData)
                    color: row.past ? root.dim : root.contentForeground
                    font.bold: !row.past
                    font.strikeout: row.modelData.pending === "delete"
                  }

                  Label {
                    visible: String(row.modelData.location || "") !== ""
                    width: parent.width
                    text: String(row.modelData.location || "")
                    color: root.faint
                    font.pixelSize: Style.font.bodySmall
                  }
                }
              }

              Label {
                id: badge
                anchors.right: parent.right
                anchors.rightMargin: Style.space(8)
                anchors.verticalCenter: parent.verticalCenter
                text: row.modelData.failed ? "󰀦" : (row.modelData.pending ? "󰔟" : (row.modelData.recurring ? "󰑖" : ""))
                color: row.modelData.failed ? Commons.Color.urgent : root.faint
                font.pixelSize: Style.font.body
              }

              MouseArea {
                id: rowMouse
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: root.showEvent(row.modelData)
              }
            }
          }
        }
      }
    }
  }

  // ==== Event page
  Component {
    id: eventPage

    Item {
      implicitHeight: eventColumn.implicitHeight

      Column {
        id: eventColumn
        anchors.horizontalCenter: parent.horizontalCenter
        width: root.railWidth
        spacing: Style.space(10)

        readonly property var ev: root.currentEvent || ({})
        readonly property var cal: root.currentEvent ? root.calendarFor(root.currentEvent) : null

        PageHeader { title: root.titleOf(eventColumn.ev) }

        DetailRow {
          icon: "󰥔"
          value: {
            var ev = eventColumn.ev
            if (!ev.id) return ""
            var start = Model.eventStart(ev)
            var date = start ? start.toLocaleDateString(root.labelLocale, strings.t("agenda.longDateFormat")) : ""
            var when = root.whenText(ev, "")
            return ev.allDay && Model.daysBetweenKeys(ev.startDate, ev.endDate) > 1 ? when : date + " · " + when
          }
        }

        Row {
          width: eventColumn.width
          spacing: Style.space(12)
          visible: eventColumn.cal !== null

          Item {
            width: Style.space(20)
            height: calName.implicitHeight

            Rectangle {
              anchors.centerIn: parent
              width: Style.space(10)
              height: width
              radius: width / 2
              color: eventColumn.cal ? eventColumn.cal.color : "transparent"
            }
          }

          Label {
            id: calName
            width: parent.width - Style.space(32)
            text: eventColumn.cal ? eventColumn.cal.name + " · " + eventColumn.cal.accountIdentity : ""
            color: root.dim
          }
        }

        DetailRow { icon: "󰍎"; value: String(eventColumn.ev.location || ""); wrap: true }
        DetailRow { icon: "󰂚"; value: eventColumn.ev.id ? root.reminderSummary(eventColumn.ev) : ""; valueColor: root.dim }
        DetailRow { icon: "󰑖"; value: eventColumn.ev.recurring ? strings.t("event.recurring") : ""; valueColor: root.dim }
        DetailRow { icon: "󰦨"; value: String(eventColumn.ev.description || ""); wrap: true }

        // A change that could not be sent.
        Column {
          visible: !!eventColumn.ev.pending
          width: eventColumn.width
          spacing: Style.space(6)

          Label {
            width: parent.width
            wrapMode: Text.Wrap
            text: eventColumn.ev.failed ? strings.t("event.changeFailed") : strings.t("event.changePending")
            color: eventColumn.ev.failed ? Commons.Color.urgent : root.dim
            font.pixelSize: Style.font.bodySmall
          }

          Row {
            visible: !!eventColumn.ev.failed
            spacing: Style.space(8)

            ActionButton {
              text: strings.t("action.retry")
              onClicked: root.resolveOperation("retry", eventColumn.ev.operation)
            }

            ActionButton {
              text: strings.t("action.discard")
              onClicked: root.resolveOperation("discard", eventColumn.ev.operation)
            }
          }
        }

        Label {
          visible: root.actionError !== ""
          width: eventColumn.width
          wrapMode: Text.Wrap
          text: root.errorText(root.actionError)
          color: Commons.Color.urgent
          font.pixelSize: Style.font.bodySmall
        }

        Flow {
          width: eventColumn.width
          spacing: Style.space(8)
          visible: root.confirming === ""

          ActionButton {
            visible: Model.safeWebUrl(eventColumn.ev.meetingUrl) !== ""
            iconText: "󰕧"
            text: strings.t("action.join")
            onClicked: root.openLink(eventColumn.ev.meetingUrl)
          }

          ActionButton {
            visible: Model.safeWebUrl(eventColumn.ev.htmlLink) !== ""
            iconText: "󰏌"
            text: strings.t("action.openWeb")
            onClicked: root.openLink(eventColumn.ev.htmlLink)
          }

          ActionButton {
            visible: !!eventColumn.ev.writable && eventColumn.ev.pending !== "delete"
            iconText: "󰏫"
            text: strings.t("action.edit")
            onClicked: root.editEvent(eventColumn.ev)
          }

          ActionButton {
            visible: !!eventColumn.ev.writable && eventColumn.ev.pending !== "delete"
            iconText: "󰆴"
            text: strings.t("action.delete")
            enabled: !root.busy
            onClicked: root.confirming = "delete"
          }
        }

        // Delete confirmation, with a choice for recurring events.
        Column {
          visible: root.confirming === "delete"
          width: eventColumn.width
          spacing: Style.space(8)

          Label {
            width: parent.width
            wrapMode: Text.Wrap
            text: eventColumn.ev.recurring && eventColumn.ev.recurringEventId ? strings.t("delete.questionRecurring") : strings.t("delete.question")
          }

          Flow {
            width: parent.width
            spacing: Style.space(8)

            ActionButton {
              text: eventColumn.ev.recurringEventId ? strings.t("scope.instance") : strings.t("action.delete")
              foreground: Commons.Color.urgent
              onClicked: root.deleteEvent("instance")
            }

            ActionButton {
              visible: !!eventColumn.ev.recurringEventId
              text: strings.t("scope.series")
              foreground: Commons.Color.urgent
              onClicked: root.deleteEvent("series")
            }

            ActionButton {
              text: strings.t("common.cancel")
              onClicked: root.confirming = ""
            }
          }
        }
      }
    }
  }

  // ==== Editor page
  Component {
    id: editorPage

    Item {
      implicitHeight: editorColumn.implicitHeight + Style.space(4)

      Column {
        id: editorColumn
        anchors.horizontalCenter: parent.horizontalCenter
        width: root.railWidth
        spacing: Style.space(8)

        readonly property bool editing: String(root.form.id || "") !== ""
        readonly property bool seriesScope: root.form.scope === "series"
        readonly property bool canRepeat: !editing || !root.form.recurring

        Component.onCompleted: Qt.callLater(function() { titleField.forceActiveFocus() })

        function handleKeys(event) {
          if (event.key === Qt.Key_Escape) {
            root.back()
            event.accepted = true
          } else if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter) && (event.modifiers & Qt.ControlModifier)) {
            root.saveForm()
            event.accepted = true
          }
        }

        PageHeader { title: editorColumn.editing ? strings.t("editor.editTitle") : strings.t("editor.newTitle") }

        TextField {
          id: titleField
          width: parent.width
          placeholderText: strings.t("editor.titlePlaceholder")
          text: String(root.form.title || "")
          foreground: root.contentForeground
          font.family: root.contentFontFamily
          font.pixelSize: Style.font.subtitle
          maximumLength: 1024
          onTextEdited: root.setForm("title", text)
          Keys.onPressed: function(event) {
            if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter)) { root.saveForm(); event.accepted = true }
            else editorColumn.handleKeys(event)
          }
        }

        // Recurring events: this occurrence or the whole series.
        Column {
          visible: editorColumn.editing && !!root.form.recurring
          width: parent.width
          spacing: Style.space(4)

          ButtonGroup {
            value: String(root.form.scope || "instance")
            options: [{ value: "instance", label: strings.t("scope.instance") }, { value: "series", label: strings.t("scope.series") }]
            foreground: root.contentForeground
            fontFamily: root.contentFontFamily
            onChanged: function(value) { root.setForm("scope", value) }
          }

          Label {
            visible: editorColumn.seriesScope
            width: parent.width
            wrapMode: Text.Wrap
            text: strings.t("editor.seriesNote")
            color: root.dim
            font.pixelSize: Style.font.bodySmall
          }
        }

        Dropdown {
          visible: !editorColumn.editing && root.writableCalendars.length > 1
          width: parent.width
          label: strings.t("editor.calendar")
          value: String(root.form.account) + "\n" + String(root.form.calendar)
          options: root.writableCalendars.map(function(c) {
            return { value: c.account + "\n" + c.id, label: c.name + (root.accounts.length > 1 ? " · " + c.accountIdentity : "") }
          })
          foreground: root.contentForeground
          fontFamily: root.contentFontFamily
          onChanged: function(value) {
            var parts = String(value).split("\n")
            root.setForm("account", parts[0])
            root.setForm("calendar", parts.slice(1).join("\n"))
          }
        }

        Row {
          visible: !editorColumn.seriesScope
          spacing: Style.space(10)
          height: Math.max(allDaySwitch.height, allDayLabel.implicitHeight)

          ToggleSwitch {
            id: allDaySwitch
            anchors.verticalCenter: parent.verticalCenter
            checked: !!root.form.allDay
            foreground: root.contentForeground
            onToggled: root.setForm("allDay", !root.form.allDay)
          }

          Label {
            id: allDayLabel
            anchors.verticalCenter: parent.verticalCenter
            text: strings.t("event.allDay")
          }
        }

        // Date and time: dates as yyyy-MM-dd, times as HH:mm.
        Row {
          visible: !editorColumn.seriesScope
          width: parent.width
          spacing: Style.space(8)

          Column {
            width: (parent.width - parent.spacing * 2) / 3
            spacing: Style.space(4)
            FieldLabel { text: root.form.allDay ? strings.t("editor.startDate") : strings.t("editor.date") }
            TextField {
              width: parent.width
              text: String(root.form.date || "")
              placeholderText: "YYYY-MM-DD"
              foreground: root.contentForeground
              font.family: root.contentFontFamily
              maximumLength: 10
              onTextEdited: root.setForm("date", text)
              Keys.onPressed: function(event) { editorColumn.handleKeys(event) }
            }
          }

          Column {
            width: (parent.width - parent.spacing * 2) / 3
            spacing: Style.space(4)
            FieldLabel { text: root.form.allDay ? strings.t("editor.endDate") : strings.t("editor.startTime") }
            TextField {
              width: parent.width
              text: String(root.form.allDay ? root.form.endDate : root.form.startTime)
              placeholderText: root.form.allDay ? "YYYY-MM-DD" : "HH:MM"
              foreground: root.contentForeground
              font.family: root.contentFontFamily
              maximumLength: 10
              onTextEdited: root.setForm(root.form.allDay ? "endDate" : "startTime", text)
              Keys.onPressed: function(event) { editorColumn.handleKeys(event) }
            }
          }

          Column {
            visible: !root.form.allDay
            width: (parent.width - parent.spacing * 2) / 3
            spacing: Style.space(4)
            FieldLabel { text: strings.t("editor.endTime") }
            TextField {
              width: parent.width
              text: String(root.form.endTime || "")
              placeholderText: "HH:MM"
              foreground: root.contentForeground
              font.family: root.contentFontFamily
              maximumLength: 5
              onTextEdited: root.setForm("endTime", text)
              Keys.onPressed: function(event) { editorColumn.handleKeys(event) }
            }
          }
        }

        Row {
          width: parent.width
          spacing: Style.space(8)

          Dropdown {
            width: editorColumn.canRepeat && !editorColumn.seriesScope ? (parent.width - parent.spacing) / 2 : parent.width
            label: strings.t("editor.reminder")
            value: String(root.form.reminder || "default")
            options: {
              var list = [{ value: "default", label: strings.t("reminder.default") }, { value: "none", label: strings.t("reminder.none") }]
              for (var i = 0; i < Model.REMINDER_PRESETS.length; i++)
                list.push({ value: String(Model.REMINDER_PRESETS[i]), label: root.reminderText(Model.REMINDER_PRESETS[i]) })
              var current = String(root.form.reminder || "")
              if (current === "custom")
                list.push({ value: "custom", label: (root.form.customMinutes || []).map(function(m) { return root.reminderText(m) }).join(", ") })
              else if (current !== "default" && current !== "none" && Model.REMINDER_PRESETS.indexOf(Number(current)) === -1)
                list.push({ value: current, label: root.reminderText(Number(current)) })
              return list
            }
            foreground: root.contentForeground
            fontFamily: root.contentFontFamily
            onChanged: function(value) { root.setForm("reminder", value) }
          }

          Dropdown {
            visible: editorColumn.canRepeat && !editorColumn.seriesScope
            width: (parent.width - parent.spacing) / 2
            label: strings.t("editor.repeat")
            value: String(root.form.repeat || "none")
            options: {
              var list = Model.REPEAT_PRESETS.map(function(p) { return { value: p, label: strings.t("repeat." + p) } })
              if (root.form.repeat === "custom") list.push({ value: "custom", label: strings.t("repeat.custom") })
              return list
            }
            foreground: root.contentForeground
            fontFamily: root.contentFontFamily
            onChanged: function(value) { root.setForm("repeat", value) }
          }
        }

        Column {
          width: parent.width
          spacing: Style.space(4)
          FieldLabel { text: strings.t("editor.location") }
          TextField {
            width: parent.width
            text: String(root.form.location || "")
            foreground: root.contentForeground
            font.family: root.contentFontFamily
            maximumLength: 2048
            onTextEdited: root.setForm("location", text)
            Keys.onPressed: function(event) { editorColumn.handleKeys(event) }
          }
        }

        Column {
          width: parent.width
          spacing: Style.space(4)
          FieldLabel { text: strings.t("editor.description") }

          Rectangle {
            width: parent.width
            height: Style.space(84)
            radius: Style.cornerRadius
            color: "transparent"
            border.width: Math.max(1, Style.normalBorderWidth)
            border.color: descriptionEdit.activeFocus
              ? Style.selectedStateColor(root.contentForeground, Commons.Color.accent)
              : Style.normalBorderFor(root.contentForeground, Commons.Color.accent)

            Flickable {
              id: descriptionScroll
              anchors.fill: parent
              anchors.margins: Style.space(8)
              contentHeight: descriptionEdit.implicitHeight
              clip: true
              boundsBehavior: Flickable.StopAtBounds

              TextEdit {
                id: descriptionEdit
                width: descriptionScroll.width
                textFormat: TextEdit.PlainText
                wrapMode: TextEdit.Wrap
                text: String(root.form.description || "")
                color: root.contentForeground
                selectionColor: Style.selectionFillFor(root.contentForeground, Commons.Color.accent)
                font.family: root.contentFontFamily
                font.pixelSize: Style.font.body
                onTextChanged: if (activeFocus && text !== root.form.description) root.setForm("description", text)
                onCursorRectangleChanged: {
                  if (cursorRectangle.y < descriptionScroll.contentY) descriptionScroll.contentY = cursorRectangle.y
                  else if (cursorRectangle.y + cursorRectangle.height > descriptionScroll.contentY + descriptionScroll.height)
                    descriptionScroll.contentY = cursorRectangle.y + cursorRectangle.height - descriptionScroll.height
                }
                Keys.onPressed: function(event) { editorColumn.handleKeys(event) }
              }
            }
          }
        }

        Label {
          visible: root.formError !== ""
          width: parent.width
          wrapMode: Text.Wrap
          text: root.formError
          color: Commons.Color.urgent
          font.pixelSize: Style.font.bodySmall
        }

        Item {
          width: parent.width
          height: saveButton.height

          Caption {
            anchors.left: parent.left
            anchors.verticalCenter: parent.verticalCenter
            text: strings.t("editor.saveHint")
            font.bold: false
            color: root.faint
          }

          Row {
            anchors.right: parent.right
            spacing: Style.space(8)

            ActionButton {
              text: strings.t("common.cancel")
              onClicked: root.back()
            }

            ActionButton {
              id: saveButton
              text: root.busy ? strings.t("editor.saving") : strings.t("editor.save")
              iconText: "󰄬"
              enabled: !root.busy
              selected: true
              onClicked: root.saveForm()
            }
          }
        }
      }
    }
  }

  // ==== Accounts page
  Component {
    id: accountsPage

    Item {
      implicitHeight: accountsColumn.implicitHeight + Style.space(4)

      Column {
        id: accountsColumn
        anchors.horizontalCenter: parent.horizontalCenter
        width: root.railWidth
        spacing: Style.space(10)

        PageHeader { title: strings.t("accounts.title") }

        Repeater {
          model: root.accounts

          Column {
            id: accountBlock
            required property var modelData
            width: accountsColumn.width
            spacing: Style.space(6)

            Item {
              width: parent.width
              height: Math.max(accountName.implicitHeight + accountState.implicitHeight, signOut.height)

              Column {
                anchors.left: parent.left
                anchors.right: signOut.left
                anchors.rightMargin: Style.space(8)
                anchors.verticalCenter: parent.verticalCenter

                Label {
                  id: accountName
                  width: parent.width
                  text: String(accountBlock.modelData.identity)
                  font.bold: true
                }

                Label {
                  id: accountState
                  width: parent.width
                  text: {
                    var a = accountBlock.modelData
                    var name = root.providerName(a.provider)
                    if (a.error) return name + " · " + root.errorText(a.error.code)
                    var age = Model.minutesSince(a.lastSync, root.nowMs)
                    if (age < 0) return name
                    return name + " · " + (age < 1 ? strings.t("status.syncedNow") : strings.tn("status.syncedMinutes", age).arg(Commons.I18n.formatNumber(age)))
                  }
                  color: accountBlock.modelData.error ? Commons.Color.urgent : root.dim
                  font.pixelSize: Style.font.bodySmall
                }
              }

              ActionButton {
                id: signOut
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                visible: root.confirming !== "logout:" + accountBlock.modelData.id
                text: accountBlock.modelData.error && accountBlock.modelData.error.code === "reauth"
                  ? strings.t("accounts.reconnect") : strings.t("accounts.signOut")
                onClicked: {
                  if (accountBlock.modelData.error && accountBlock.modelData.error.code === "reauth") root.startLogin(accountBlock.modelData.provider)
                  else root.confirming = "logout:" + accountBlock.modelData.id
                }
              }
            }

            Column {
              visible: root.confirming === "logout:" + accountBlock.modelData.id
              width: parent.width
              spacing: Style.space(6)

              Label {
                width: parent.width
                wrapMode: Text.Wrap
                text: strings.t("accounts.signOutQuestion")
                font.pixelSize: Style.font.bodySmall
              }

              Row {
                spacing: Style.space(8)
                ActionButton {
                  text: strings.t("accounts.signOut")
                  foreground: Commons.Color.urgent
                  onClicked: root.logout(accountBlock.modelData.id)
                }
                ActionButton {
                  text: strings.t("common.cancel")
                  onClicked: root.confirming = ""
                }
              }
            }

            Repeater {
              model: accountBlock.modelData.calendars || []

              Item {
                id: calendarRow
                required property var modelData
                width: accountBlock.width
                height: Math.max(calendarToggle.height, calendarLabel.implicitHeight)

                Rectangle {
                  id: swatch
                  anchors.left: parent.left
                  anchors.leftMargin: Style.space(4)
                  anchors.verticalCenter: parent.verticalCenter
                  width: Style.space(10)
                  height: width
                  radius: width / 2
                  color: calendarRow.modelData.color
                  opacity: calendarRow.modelData.enabled ? 1 : 0.4
                }

                Label {
                  id: calendarLabel
                  anchors.left: swatch.right
                  anchors.right: calendarToggle.left
                  anchors.leftMargin: Style.space(10)
                  anchors.rightMargin: Style.space(8)
                  anchors.verticalCenter: parent.verticalCenter
                  text: calendarRow.modelData.name + (calendarRow.modelData.writable ? "" : " · " + strings.t("accounts.readOnly"))
                  color: calendarRow.modelData.enabled ? root.contentForeground : root.dim
                }

                ToggleSwitch {
                  id: calendarToggle
                  anchors.right: parent.right
                  anchors.verticalCenter: parent.verticalCenter
                  checked: !!calendarRow.modelData.enabled
                  foreground: root.contentForeground
                  onToggled: {
                    var c = { account: accountBlock.modelData.id, id: calendarRow.modelData.id }
                    root.setCalendarEnabled(c, !calendarRow.modelData.enabled)
                  }
                }
              }
            }

            Rectangle {
              width: parent.width
              height: Style.spacing.hairline
              color: root.contentForeground
              opacity: 0.1
            }
          }
        }

        Caption { text: strings.t("accounts.add").toUpperCase() }

        // Google now; the rest of the list shows what the provider seam is for.
        Item {
          width: parent.width
          height: Math.max(googleLabel.implicitHeight + googleHint.implicitHeight, googleButton.height)

          Column {
            anchors.left: parent.left
            anchors.right: googleButton.left
            anchors.rightMargin: Style.space(8)
            anchors.verticalCenter: parent.verticalCenter

            Label {
              id: googleLabel
              width: parent.width
              text: root.providerName("google")
            }

            Label {
              id: googleHint
              width: parent.width
              wrapMode: Text.Wrap
              text: root.googleClient === "" && root.statusLoaded ? strings.t("accounts.googleNotConfigured") : strings.t("accounts.googleHint")
              color: root.googleClient === "" && root.statusLoaded ? Commons.Color.urgent : root.faint
              font.pixelSize: Style.font.bodySmall
            }
          }

          ActionButton {
            id: googleButton
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            text: strings.t("accounts.signIn")
            iconText: "󰊭"
            enabled: root.loginState !== "waiting" && root.googleClient !== ""
            onClicked: root.startLogin("google")
          }
        }

        Column {
          visible: root.loginState !== ""
          width: parent.width
          spacing: Style.space(6)

          Label {
            width: parent.width
            wrapMode: Text.Wrap
            text: root.loginState === "waiting" ? strings.t("accounts.waiting") : root.errorText(root.loginError)
            color: root.loginState === "error" ? Commons.Color.urgent : root.dim
            font.pixelSize: Style.font.bodySmall
          }

          Row {
            visible: root.loginState === "waiting"
            spacing: Style.space(8)

            ActionButton {
              visible: root.loginUrl !== ""
              text: strings.t("accounts.openAgain")
              onClicked: Qt.openUrlExternally(root.loginUrl)
            }

            ActionButton {
              text: strings.t("common.cancel")
              onClicked: root.cancelLogin()
            }
          }
        }

        Repeater {
          model: ["caldav", "microsoft", "ics"]

          Item {
            required property var modelData
            width: accountsColumn.width
            height: laterLabel.implicitHeight

            Label {
              id: laterLabel
              anchors.left: parent.left
              anchors.right: laterTag.left
              text: root.providerName(parent.modelData)
              color: root.faint
            }

            Label {
              id: laterTag
              anchors.right: parent.right
              text: strings.t("accounts.comingLater")
              color: root.faint
              font.pixelSize: Style.font.bodySmall
            }
          }
        }

        Label {
          visible: root.secretStore === "file"
          width: parent.width
          wrapMode: Text.Wrap
          text: strings.t("accounts.fileStore")
          color: Commons.Color.urgent
          font.pixelSize: Style.font.bodySmall
        }

        // Unsent changes that need a decision.
        Repeater {
          model: root.operations.filter(function(op) { return op.state === "failed" })

          Item {
            required property var modelData
            width: accountsColumn.width
            height: Math.max(opLabel.implicitHeight, opButtons.height)

            Label {
              id: opLabel
              anchors.left: parent.left
              anchors.right: opButtons.left
              anchors.rightMargin: Style.space(8)
              anchors.verticalCenter: parent.verticalCenter
              wrapMode: Text.Wrap
              text: strings.t("operation." + parent.modelData.kind).arg(String(parent.modelData.title || strings.t("event.untitled")))
                + " — " + root.errorText(parent.modelData.error ? parent.modelData.error.code : "generic")
              color: Commons.Color.urgent
              font.pixelSize: Style.font.bodySmall
            }

            Row {
              id: opButtons
              anchors.right: parent.right
              anchors.verticalCenter: parent.verticalCenter
              spacing: Style.space(6)
              ActionButton { text: strings.t("action.retry"); onClicked: root.resolveOperation("retry", parent.parent.modelData.id) }
              ActionButton { text: strings.t("action.discard"); onClicked: root.resolveOperation("discard", parent.parent.modelData.id) }
            }
          }
        }

        Label {
          width: parent.width
          wrapMode: Text.Wrap
          text: strings.t("accounts.privacy")
          color: root.faint
          font.pixelSize: Style.font.bodySmall
        }
      }
    }
  }
}
