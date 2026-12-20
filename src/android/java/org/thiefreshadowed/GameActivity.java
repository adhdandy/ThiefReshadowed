// The app's activity: Android's NativeActivity, which runs the game
// (libthiefreshadowed.so), with the saves kept in the player's Google Drive.
//
// The save and load screens' Cloud Saves button (src/hle/menus.cpp) opens cloudSaves().
// The first time the player signs in with a code: Google gives one, the player
// types it on Google's page, in any browser, and allows the app to use Drive.
// The access asked for (drive.file) covers the files the app itself made and
// nothing else. The saves go into one file, "Thief Reshadowed/saves.dat",
// which src/android/cloud_saves.cpp packs; it calls savesCopied() when the
// game has saved and the pack is new.
//
// A code, and not Android's own account screens, because those know an app by
// its signing key, and everyone who builds this app has their own. The code
// works for any copy with the project's client ID (GoogleClient).
// No Google library: all of it is Google's web interface.
//
// A copy in Drive that this phone did not put there is never replaced unasked.
package org.thiefreshadowed;

import android.app.AlertDialog;
import android.app.NativeActivity;
import android.content.ActivityNotFoundException;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.net.Uri;
import android.os.Bundle;
import android.util.Log;
import android.widget.Toast;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.net.URLEncoder;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.text.DateFormat;
import java.util.Date;
import java.util.concurrent.Executors;
import java.util.concurrent.ScheduledExecutorService;
import java.util.concurrent.TimeUnit;

public final class GameActivity extends NativeActivity {
  private static final String TAG = "ThiefReshadowed";
  private static final String TITLE = "Cloud saves";
  private static final String SCOPE = "https://www.googleapis.com/auth/drive.file";
  private static final String CODE = "https://oauth2.googleapis.com/device/code";
  private static final String TOKEN = "https://oauth2.googleapis.com/token";
  private static final String HOST = "https://www.googleapis.com/";
  private static final String FILES = HOST + "drive/v3/files";
  private static final String UPLOAD = HOST + "upload/drive/v3/files";
  private static final String FOLDER = "Thief Reshadowed";
  private static final String NAME = "saves.dat";
  private static final String FIELDS = "id,md5Checksum,modifiedTime";
  private static final int RETRY_SECONDS = 60;
  private static final String NOT_ALLOWED =
      "The sign-in did not go through: Google Drive was not allowed. Cloud saves stay off.";

  // Settings. The sign-in: Google's lasting token, and the account's address
  // to show. ON once the player has settled which saves to keep; then the MD5
  // of the copy this phone last put in Drive (or took from it), when that was,
  // and whether Drive has another's copy. A code the player has been given
  // and not used yet is kept too: Android may close the game while the
  // browser is in front.
  private static final String REFRESH = "refresh", EMAIL = "email", ON = "on", SENT = "sent", TIME = "time",
      CONFLICT = "conflict", DEVICE = "device", DEVICE_END = "device_end", DEVICE_WAIT = "device_wait";

  // Everything that talks to Google runs here, one thing at a time.
  private final ScheduledExecutorService work = Executors.newSingleThreadScheduledExecutor();
  private boolean retryDue;       // on `work`
  private String access;          // on `work`: the token of the hour
  private long accessEnd;         // on `work`
  private boolean busy;           // on the main thread
  private AlertDialog codeShown;  // on the main thread
  private String codeText;        // on the main thread
  private boolean left;           // on the main thread: the player went to Google's page

  /** The copy in Drive. */
  private static final class Remote {
    String folder, id, md5 = "", modified = "";
    boolean exists() { return id != null; }
  }

  /** The sign-in is gone: it ran out, or the player took it back. */
  private static final class SignInNeeded extends IOException {
    SignInNeeded() { super("sign-in needed"); }
  }

  /** Drive answered with an error. */
  private static final class DriveError extends IOException {
    final String reason;
    DriveError(int status, String text) {
      super("Google answered " + status + (text.isEmpty() ? "" : ": " + text));
      reason = text;
    }
  }

  private interface Task { void run() throws Exception; }

  // --- called by the native side, on any thread ------------------------------

  /** The save and load screens' button. */
  public void cloudSaves() {
    runOnUiThread(this::menu);
  }

  /** cloud/saves.dat is new. */
  public void savesCopied() {
    work.execute(() -> sync(false));
  }

  /** The copy taken from Drive was put in place as the game started. */
  public void savesRestored() {
    toast("Cloud saves are on, and your saves from Google Drive are on this phone.");
  }
  public void savesNotRestored() {
    tell("Google Drive's saves could not be put on this phone. The phone's own saves are unchanged.");
  }

  // --- the player's side (main thread) ---------------------------------------

  private SharedPreferences settings() { return getSharedPreferences("cloud_saves", MODE_PRIVATE); }

  @Override
  protected void onCreate(Bundle state) {
    super.onCreate(state);
    final String device = settings().getString(DEVICE, null);
    if (device == null) return;
    toast("Cloud saves: waiting for Google to confirm the sign-in.");
    work.execute(() -> waitForSignIn(device));
  }

  // Back from Google's page: what the sign-in is waiting for.
  @Override
  protected void onResume() {
    super.onResume();
    if (left) showStatus("Waiting for Google to confirm the sign-in. This takes a few seconds once you have allowed it.");
    left = false;
  }

  // Under the code, while it is shown.
  private void showStatus(String text) {
    runOnUiThread(() -> {
      if (codeShown != null && !isDestroyed()) codeShown.setMessage(codeText + "\n\n" + text);
    });
  }

  private void menu() {
    if (isFinishing() || busy) return;
    final SharedPreferences s = settings();
    if (!s.contains(REFRESH)) {
      askForCode();
      return;
    }
    if (!s.getBoolean(ON, false) || s.getBoolean(CONFLICT, false)) {
      connect();
      return;
    }
    final long time = s.getLong(TIME, 0);
    final String last = time == 0 ? "after your next save"
        : DateFormat.getDateTimeInstance(DateFormat.MEDIUM, DateFormat.SHORT).format(new Date(time));
    dialog("On. Each save goes to the \"" + FOLDER + "\" folder in Google Drive.\n\n"
        + (s.contains(EMAIL) ? "Account: " + s.getString(EMAIL, "") + "\n" : "") + (time == 0 ? "First upload: " : "Last upload: ") + last)
        .setPositiveButton("Close", null)
        .setNeutralButton("Turn off", (d, w) -> {
          settings().edit().clear().apply();
          work.execute(() -> access = null);
          toast("Cloud saves are off. The copy in Google Drive stays there.");
        })
        .setNegativeButton("Restore", (d, w) -> restoreAsked())
        .show();
  }

  // --- signing in -------------------------------------------------------------

  // Gets a code from Google and shows it.
  private void askForCode() {
    busy = true;
    inBackground(() -> {
      final JSONObject answer = post(CODE, "client_id", client().id, "scope", SCOPE);
      final String code = answer.getString("user_code"), page = answer.getString("verification_url");
      settings().edit().putString(DEVICE, answer.getString("device_code"))
          .putLong(DEVICE_END, System.currentTimeMillis() + 1000L * answer.getInt("expires_in"))
          .putInt(DEVICE_WAIT, answer.optInt("interval", 5)).commit();
      runOnUiThread(() -> showCode(code, page));
      waitLater(answer.getString("device_code"));
    });
  }

  private void showCode(String code, String page) {
    if (isFinishing()) return;
    codeText = "To keep your saves in your Google Drive, sign in at\n" + page + "\nwith this code:\n\n"
        + code + "\n\nThe app will only see the files it makes itself.";
    codeShown = dialog(codeText)
        .setPositiveButton("Copy code and open", null)
        .setNegativeButton("Cancel", (d, w) -> forgetCode())
        .setCancelable(false)
        .show();
    // Set here, not above, so that the code stays on the screen.
    codeShown.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener(v -> {
      getSystemService(ClipboardManager.class).setPrimaryClip(ClipData.newPlainText("code", code));
      try {
        startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(page)));
        left = true;
      } catch (ActivityNotFoundException e) {
        toast("There is no browser here. Open the page on another device.");
      }
    });
  }

  private void forgetCode() {
    settings().edit().remove(DEVICE).remove(DEVICE_END).remove(DEVICE_WAIT).apply();
    runOnUiThread(() -> {
      if (codeShown != null && !isDestroyed()) codeShown.dismiss();
      codeShown = null;
    });
  }

  private void waitLater(String device) {
    work.schedule(() -> waitForSignIn(device), settings().getInt(DEVICE_WAIT, 5), TimeUnit.SECONDS);
  }

  // Asks whether the player is done on Google's page; again and again, as Google wants it.
  private void waitForSignIn(String device) {
    final SharedPreferences s = settings();
    if (!device.equals(s.getString(DEVICE, null))) return;  // cancelled
    String problem;
    try {
      final JSONObject answer = post(TOKEN, "client_id", client().id, "client_secret", client().secret,
          "device_code", device, "grant_type", "urn:ietf:params:oauth:grant-type:device_code");
      if (!device.equals(s.getString(DEVICE, null))) return;
      // Google's page lets the player sign in without allowing Drive.
      if (!(" " + answer.optString("scope", SCOPE) + " ").contains(" " + SCOPE + " ")) {
        forgetCode();
        tell(NOT_ALLOWED);
        return;
      }
      keep(answer);
      s.edit().putString(REFRESH, answer.getString("refresh_token")).commit();
      forgetCode();
      runOnUiThread(this::connect);
      return;
    } catch (DriveError e) {
      if (e.reason.equals("slow_down")) s.edit().putInt(DEVICE_WAIT, s.getInt(DEVICE_WAIT, 5) + 5).apply();
      if (e.reason.equals("access_denied")) problem = NOT_ALLOWED;
      else if (e.reason.equals("expired_token")) problem = "The code has run out. Press Cloud Saves for a new one.";
      else if (e.reason.equals("slow_down") || e.reason.equals("authorization_pending")) problem = null;
      else problem = e.getMessage();
    } catch (IOException e) {
      problem = null;  // no connection for now
      showStatus("Google cannot be reached at the moment. Trying again.");
    } catch (Exception e) {
      Log.w(TAG, "cloud saves", e);
      problem = "The sign-in did not work. Try again.";
    }
    if (problem == null && System.currentTimeMillis() > s.getLong(DEVICE_END, 0))
      problem = "The code has run out. Press Cloud Saves for a new one.";
    if (problem == null) {
      waitLater(device);
      return;
    }
    forgetCode();
    tell(problem);
  }

  // The project's client at Google, as the build put it in the manifest.
  private GoogleClient client() throws Exception {
    return new GoogleClient(getPackageManager().getApplicationInfo(getPackageName(), PackageManager.GET_META_DATA)
        .metaData.getString("org.thiefreshadowed.GOOGLE_CLIENT", ""));
  }

  private void keep(JSONObject answer) throws JSONException {
    access = answer.getString("access_token");
    accessEnd = System.currentTimeMillis() + 1000L * (answer.optInt("expires_in", 3600) - 60);
  }

  private String token() throws Exception {
    if (access != null && System.currentTimeMillis() < accessEnd) return access;
    final String refresh = settings().getString(REFRESH, null);
    if (refresh == null) throw new SignInNeeded();
    try {
      keep(post(TOKEN, "client_id", client().id, "client_secret", client().secret,
          "refresh_token", refresh, "grant_type", "refresh_token"));
    } catch (DriveError e) {
      if (!e.reason.equals("invalid_grant")) throw e;
      access = null;
      settings().edit().remove(REFRESH).apply();
      throw new SignInNeeded();
    }
    return access;
  }

  // A form, as Google's sign-in takes it.
  private static JSONObject post(String url, String... fields) throws IOException, JSONException {
    final StringBuilder form = new StringBuilder();
    for (int i = 0; i < fields.length; i += 2)
      form.append(i == 0 ? "" : "&").append(fields[i]).append('=').append(encode(fields[i + 1]));
    final HttpURLConnection c = (HttpURLConnection) new URL(url).openConnection();
    timeouts(c);
    c.setRequestMethod("POST");
    c.setDoOutput(true);
    c.setRequestProperty("Content-Type", "application/x-www-form-urlencoded");
    try (OutputStream out = c.getOutputStream()) {
      out.write(form.toString().getBytes(StandardCharsets.UTF_8));
    }
    check(c);
    return json(c);
  }

  // --- which saves to keep ------------------------------------------------------

  // Settles which copy is to be kept, before anything is uploaded.
  private void connect() {
    busy = true;
    inBackground(() -> {
      if (!settings().contains(EMAIL)) {
        final JSONObject user = json(open("GET", HOST + "drive/v3/about?fields=user", null)).optJSONObject("user");
        if (user != null && user.has("emailAddress"))
          settings().edit().putString(EMAIL, user.getString("emailAddress")).apply();
      }
      final Remote remote = find();
      final String mine = localMd5();
      final boolean theirs = remote.exists() && !remote.md5.equals(mine)
          && !remote.md5.equals(settings().getString(SENT, ""));
      if (!theirs) {
        turnOn(remote.exists() ? remote.md5 : "");
        tellOn(sync(true));
        return;
      }
      runOnUiThread(() -> {
        if (isFinishing()) return;
        dialog("Google Drive already has saves, from " + when(remote.modified) + ".\n\n"
            + "Use those, or replace them with this phone's?")
            .setPositiveButton("Use Drive's", (d, w) -> inBackground(() -> restore(remote)))
            .setNegativeButton("Use this phone's", (d, w) -> inBackground(() -> {
              turnOn(remote.md5);
              tellOn(sync(true));
            }))
            .setNeutralButton("Cancel", (d, w) -> tell("Cloud saves are not on yet. Press Cloud Saves to choose which saves to keep."))
            .setCancelable(false)
            .show();
      });
    });
  }

  // The end of signing in.
  private void tellOn(String state) {
    final String email = settings().getString(EMAIL, "");
    tell("You are signed in" + (email.isEmpty() ? "" : " as " + email) + " and cloud saves are on.\n\n" + state);
  }

  private void restoreAsked() {
    busy = true;
    inBackground(() -> {
      final Remote remote = find();
      if (!remote.exists()) {
        toast("There are no saves in Google Drive yet.");
        return;
      }
      runOnUiThread(() -> {
        if (isFinishing()) return;
        dialog("Replace this phone's saves with Google Drive's, from " + when(remote.modified) + "?\n\n"
            + "The game restarts. Anything since your last save is lost.")
            .setPositiveButton("Restore", (d, w) -> inBackground(() -> restore(remote)))
            .setNegativeButton("Cancel", null)
            .show();
      });
    });
  }

  private AlertDialog.Builder dialog(String text) {
    return new AlertDialog.Builder(this).setTitle(TITLE).setMessage(text);
  }

  private void toast(String text) {
    runOnUiThread(() -> Toast.makeText(this, text, Toast.LENGTH_LONG).show());
  }

  private static String when(String rfc3339) {
    try {
      return DateFormat.getDateTimeInstance(DateFormat.MEDIUM, DateFormat.SHORT)
          .format(Date.from(java.time.Instant.parse(rfc3339)));
    } catch (RuntimeException e) {
      return "an unknown date";
    }
  }

  // For what the player has asked for: says what went wrong.
  private void inBackground(Task task) {
    work.execute(() -> {
      String problem = null;
      try {
        task.run();
      } catch (SignInNeeded e) {
        problem = "The sign-in has run out. Press Cloud Saves to sign in again.";
      } catch (DriveError e) {
        Log.w(TAG, "cloud saves", e);
        problem = e.getMessage();
      } catch (Exception e) {
        Log.w(TAG, "cloud saves", e);
        problem = "Google could not be reached. Check the connection and try again.";
      }
      final String text = problem;
      runOnUiThread(() -> busy = false);
      if (text != null) tell(text);
    });
  }

  private void tell(String text) {
    runOnUiThread(() -> {
      if (!isFinishing()) dialog(text).setPositiveButton("OK", null).show();
    });
  }

  // --- the copies (on `work`) ------------------------------------------------

  private File cloudFolder() {
    final File external = getExternalFilesDir(null);
    return new File(external != null ? external : getFilesDir(), "cloud");
  }

  private void turnOn(String sent) {
    settings().edit().putBoolean(ON, true).putString(SENT, sent).putBoolean(CONFLICT, false).apply();
  }

  // Uploads the packed saves when they are new. Quiet, but for what needs the
  // player; `asked` is for when the player has just turned cloud saves on and
  // is told what this answers.
  private String sync(boolean asked) {
    final SharedPreferences s = settings();
    final File file = new File(cloudFolder(), NAME);
    if (!s.contains(REFRESH) || !s.getBoolean(ON, false) || s.getBoolean(CONFLICT, false) || !file.isFile())
      return "Your saves go to Google Drive after your next save.";
    // A newer pack takes the file's place by renaming, so this one stays whole while it is open.
    try (FileInputStream in = new FileInputStream(file)) {
      final String mine = md5(in), sent = s.getString(SENT, "");
      if (mine.equals(sent)) return "Your saves are in Google Drive already.";
      final Remote remote = find();
      if (remote.exists() && !remote.md5.equals(sent) && !remote.md5.equals(mine)) {
        s.edit().putBoolean(CONFLICT, true).apply();
        toast("Google Drive has saves from another phone. Open Cloud Saves on the save screen to choose.");
        return "Google Drive has saves from another phone: press Cloud Saves to choose.";
      }
      final boolean first = s.getLong(TIME, 0) == 0;
      if (!remote.md5.equals(mine)) {
        in.getChannel().position(0);
        upload(remote, in, in.getChannel().size(), mine);
      }
      // Not when cloud saves were turned off meanwhile.
      if (s.getBoolean(ON, false))
        s.edit().putString(SENT, mine).putLong(TIME, System.currentTimeMillis()).apply();
      Log.i(TAG, "cloud saves: uploaded " + in.getChannel().size() + " bytes");
      if (first && !asked) toast("Your saves are in Google Drive.");
      return "Your saves are in Google Drive.";
    } catch (SignInNeeded e) {
      toast("Google Drive needs you to sign in again: press Cloud Saves on the save screen.");
      return "But Google asks for the sign-in again: press Cloud Saves.";
    } catch (Exception e) {
      Log.w(TAG, "cloud saves: not uploaded, trying again later", e);
      if (!retryDue) {
        retryDue = true;
        work.schedule(() -> {
          retryDue = false;
          sync(false);
        }, RETRY_SECONDS, TimeUnit.SECONDS);
      }
      return "Your saves could not be uploaded just now. The game keeps trying while it runs.";
    }
  }

  private String localMd5() throws IOException {
    final File file = new File(cloudFolder(), NAME);
    if (!file.isFile()) return "";
    try (FileInputStream in = new FileInputStream(file)) {
      return md5(in);
    }
  }

  // Puts Drive's copy beside the game's saves and starts the app again: the
  // native side unpacks it before the game starts (cloud_saves.cpp).
  private void restore(Remote remote) throws Exception {
    final File folder = cloudFolder(), part = new File(folder, "restore.part"), file = new File(folder, "restore.dat");
    if (!folder.isDirectory() && !folder.mkdirs()) throw new IOException("no folder for the copy");
    final HttpURLConnection c = open("GET", FILES + "/" + remote.id + "?alt=media", null);
    try (InputStream in = c.getInputStream(); OutputStream out = new FileOutputStream(part)) {
      copy(in, out);
    } finally {
      c.disconnect();
    }
    try (FileInputStream in = new FileInputStream(part)) {
      if (!md5(in).equals(remote.md5)) throw new IOException("the copy did not arrive whole");
    }
    if (!part.renameTo(file)) throw new IOException("the copy could not be kept");
    settings().edit().putBoolean(ON, true).putString(SENT, remote.md5).putBoolean(CONFLICT, false)
        .putLong(TIME, System.currentTimeMillis()).commit();
    runOnUiThread(() -> {
      startActivity(Intent.makeRestartActivityTask(getComponentName()));
      Runtime.getRuntime().exit(0);
    });
  }

  // --- Google Drive (on `work`) ----------------------------------------------

  // The app's folder (made when it is not there) and the copy in it, if any.
  private Remote find() throws Exception {
    final Remote r = new Remote();
    final String type = "application/vnd.google-apps.folder";
    JSONArray found = list("name = '" + FOLDER + "' and mimeType = '" + type + "' and trashed = false");
    if (found.length() > 0) {
      r.folder = found.getJSONObject(0).getString("id");
    } else {
      final JSONObject folder = new JSONObject().put("name", FOLDER).put("mimeType", type);
      r.folder = json(open("POST", FILES + "?fields=id", folder)).getString("id");
      return r;
    }
    found = list("'" + r.folder + "' in parents and name = '" + NAME + "' and trashed = false");
    if (found.length() > 0) {
      final JSONObject f = found.getJSONObject(0);
      r.id = f.getString("id");
      r.md5 = f.optString("md5Checksum");
      r.modified = f.optString("modifiedTime");
    }
    return r;
  }

  private JSONArray list(String query) throws Exception {
    final String url = FILES + "?orderBy=createdTime&fields=" + encode("files(" + FIELDS + ")") + "&q=" + encode(query);
    return json(open("GET", url, null)).getJSONArray("files");
  }

  // A resumable upload: one request for the place, one with the bytes.
  private void upload(Remote remote, InputStream in, long size, String md5) throws Exception {
    final String options = "?uploadType=resumable&fields=" + encode(FIELDS);
    final JSONObject about = new JSONObject();
    if (!remote.exists()) about.put("name", NAME).put("parents", new JSONArray().put(remote.folder));
    final HttpURLConnection start = remote.exists()
        ? open("PATCH", UPLOAD + "/" + remote.id + options, about)
        : open("POST", UPLOAD + options, about);
    final String place = start.getHeaderField("Location");
    start.disconnect();
    if (place == null || !place.startsWith(HOST)) throw new IOException("no place to upload to");
    final HttpURLConnection c = (HttpURLConnection) new URL(place).openConnection();
    timeouts(c);
    c.setRequestMethod("PUT");
    c.setDoOutput(true);
    c.setFixedLengthStreamingMode(size);
    c.setRequestProperty("Content-Type", "application/octet-stream");
    try (OutputStream out = c.getOutputStream()) {
      copy(in, out);
    }
    check(c);
    if (!json(c).optString("md5Checksum").equals(md5)) throw new IOException("the copy did not arrive whole");
  }

  // Sends a request and checks the answer, with a new token when the old one has run out.
  private HttpURLConnection open(String method, String url, JSONObject body) throws Exception {
    for (int attempt = 0; ; ++attempt) {
      final String token = token();
      final HttpURLConnection c = (HttpURLConnection) new URL(url).openConnection();
      timeouts(c);
      c.setRequestMethod(method);
      c.setRequestProperty("Authorization", "Bearer " + token);
      if (body != null) {
        c.setDoOutput(true);
        c.setRequestProperty("Content-Type", "application/json; charset=UTF-8");
        try (OutputStream out = c.getOutputStream()) {
          out.write(body.toString().getBytes(StandardCharsets.UTF_8));
        }
      }
      if (c.getResponseCode() == HttpURLConnection.HTTP_UNAUTHORIZED && attempt == 0) {
        c.disconnect();
        access = null;
        continue;
      }
      check(c);
      return c;
    }
  }

  private static void timeouts(HttpURLConnection c) {
    c.setConnectTimeout(20_000);
    c.setReadTimeout(60_000);
  }

  private static void check(HttpURLConnection c) throws IOException {
    final int status = c.getResponseCode();
    if (status >= 200 && status < 300) return;
    String text = "";
    try (InputStream in = c.getErrorStream()) {
      if (in != null) {
        // Drive: {"error": {"message": ...}}; the sign-in: {"error": "..."}.
        final JSONObject answer = new JSONObject(text(in)), error = answer.optJSONObject("error");
        text = error != null ? error.optString("message") : answer.optString("error");
      }
    } catch (JSONException e) {
      // No reason given.
    }
    c.disconnect();
    throw new DriveError(status, text);
  }

  private static JSONObject json(HttpURLConnection c) throws IOException, JSONException {
    try (InputStream in = c.getInputStream()) {
      return new JSONObject(text(in));
    } finally {
      c.disconnect();
    }
  }

  private static String encode(String s) throws IOException { return URLEncoder.encode(s, "UTF-8"); }

  private static String text(InputStream in) throws IOException {
    final ByteArrayOutputStream out = new ByteArrayOutputStream();
    copy(in, out);
    return new String(out.toByteArray(), StandardCharsets.UTF_8);
  }

  private static void copy(InputStream in, OutputStream out) throws IOException {
    final byte[] buffer = new byte[1 << 16];
    for (int n; (n = in.read(buffer)) > 0; ) out.write(buffer, 0, n);
  }

  private static String md5(InputStream in) throws IOException {
    try {
      final MessageDigest digest = MessageDigest.getInstance("MD5");
      final byte[] buffer = new byte[1 << 16];
      for (int n; (n = in.read(buffer)) > 0; ) digest.update(buffer, 0, n);
      final StringBuilder hex = new StringBuilder();
      for (byte b : digest.digest()) hex.append(String.format("%02x", b));
      return hex.toString();
    } catch (NoSuchAlgorithmException e) {
      throw new IOException(e);
    }
  }
}
