// Test harness: hosts WeatherView instances in an ordinary window, so the
// glyphs, the menu and the location window can be checked with a screenshot
// without touching Deskbar. Not part of the product.
//
//   g++ -Wno-multichar -o testwin tools/testwin.cpp -lbe -lbnetapi -lnetwork
//   ./testwin glyphs | menu | location [query [pick]]
//   ./testwin alerts SAMPLE.html [LAT LON]
//
// alerts: once the real fetch is in, the alerts of a recorded KMA page
// (tools/samples/) for the place at LAT LON (default Ulleungdo, which the
// 2026-12-18 sample has a warning for) are handed to the view as a fetch
// would hand them: the tray mark, the notification and the menu.
#define private public
#define main rweather_main
#include "../rweather.cpp"
#undef main
#undef private

static const int kCodes[] = { 0, 0, 2, 2, 3, 45, 61, 80, 71, 95, 51 };
static const bool kDay[] = { true, false, true, false, true, true, true,
	true, true, true, true };

class TestApp : public BApplication {
public:
	TestApp(const char* mode, const char* query, bool pick)
		: BApplication("application/x-vnd.rainygirl-RWeather-test"),
		fMode(mode),
		fQuery(query),
		fPick(pick)
	{
	}

	virtual void ReadyToRun()
	{
		BWindow* window = new BWindow(BRect(200, 200, 760, 240), "rweather test",
			B_TITLED_WINDOW, B_NOT_RESIZABLE | B_QUIT_ON_WINDOW_CLOSE);
		BView* back = new BView(window->Bounds(), "back", B_FOLLOW_ALL, 0);
		back->SetViewColor(ui_color(B_MENU_BACKGROUND_COLOR));
		window->AddChild(back);
		int count = strcmp(fMode, "glyphs") == 0 ? 11 : 1;
		for (int i = 0; i < count; i++) {
			WeatherView* view = new WeatherView(BRect(4 + i * 50, 12,
				4 + i * 50 + 44, 27));
			back->AddChild(view);
			fView = view;
		}
		window->Show();
		if (count > 1) {
			// Let the real fetch land first, then overwrite what it drew.
			snooze(8000000);
			if (window->Lock()) {
				for (int i = 0; i < count; i++) {
					WeatherView* view = (WeatherView*)back->ChildAt(i);
					view->fValid = true;
					view->fWeather.code = kCodes[i];
					view->fWeather.isDay = kDay[i];
					view->fWeather.temperature = -3 + i * 3;
					view->Invalidate();
				}
				window->Unlock();
			}
		}
		if (strcmp(fMode, "alerts") == 0) {
			snooze(10000000);
			InjectAlerts();
			snooze(3000000);
			if (window->Lock()) {
				fView->MouseDown(BPoint(5, 5));
				window->Unlock();
			}
			return;
		}
		if (strcmp(fMode, "glyphs") != 0) {
			snooze(4000000);
			if (window->Lock()) {
				if (strcmp(fMode, "menu") == 0)
					fView->MouseDown(BPoint(5, 5));
				else {
					BMessage message(kMsgLocation);
					window->PostMessage(&message, fView);
				}
				window->Unlock();
			}
			if (fQuery != NULL) {
				// Type a query into the location window and press Search.
				snooze(2000000);
				BLooper* looper = NULL;
				fView->fLocationWindow.Target(&looper);
				LocationWindow* location = dynamic_cast<LocationWindow*>(looper);
				if (location != NULL && location->Lock()) {
					location->fQuery->SetText(fQuery);
					location->PostMessage(kMsgSearch);
					location->Unlock();
				}
				if (fPick) {
					snooze(6000000);
					location->PostMessage(kMsgPick);
				}
			}
		}
	}

private:
	void InjectAlerts()
	{
		FILE* file = fopen(fQuery != NULL ? fQuery : "", "rb");
		if (file == NULL) {
			fprintf(stderr, "cannot read the sample\n");
			return;
		}
		BString html;
		char buffer[4096];
		size_t got;
		while ((got = fread(buffer, 1, sizeof(buffer), file)) > 0)
			html.Append(buffer, got);
		fclose(file);

		int zone = AlertZone(fLatitude, fLongitude);
		Alerts alerts;
		memset(&alerts, 0, sizeof(alerts));
		alerts.status = zone >= 0 && ParseKmaAlerts(html.String(), zone,
			&alerts) ? kAlertsOK : kAlertsUnsupported;
		printf("zone %d, %d alerts\n", zone, (int)alerts.count);
		// The view's place, in memory only (the settings file is not saved).
		if (fView->LockLooper()) {
			fView->fSettings.latitude = fLatitude;
			fView->fSettings.longitude = fLongitude;
			snprintf(fView->fSettings.name, sizeof(fView->fSettings.name),
				"%.3f, %.3f", fLatitude, fLongitude);
			fView->UnlockLooper();
		}
		BMessage message(kMsgWeather);
		message.AddData("alerts", B_RAW_TYPE, &alerts, sizeof(alerts));
		BMessenger(fView).SendMessage(&message);
	}

public:
	double			fLatitude;
	double			fLongitude;

private:
	const char*		fMode;
	const char*		fQuery;
	bool			fPick;
	WeatherView*	fView;
};


int
main(int argc, char** argv)
{
	TestApp app(argc > 1 ? argv[1] : "glyphs", argc > 2 ? argv[2] : NULL,
		argc > 3 && strcmp(argv[3], "pick") == 0);
	app.fLatitude = argc > 4 ? atof(argv[3]) : 37.484;
	app.fLongitude = argc > 4 ? atof(argv[4]) : 130.906;
	app.Run();
	return 0;
}
