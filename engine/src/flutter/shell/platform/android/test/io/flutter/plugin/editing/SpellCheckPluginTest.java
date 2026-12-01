package io.flutter.plugin.editing;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertThrows;
import static org.mockito.Mockito.any;
import static org.mockito.Mockito.eq;
import static org.mockito.Mockito.isNull;
import static org.mockito.Mockito.mock;
import static org.mockito.Mockito.never;
import static org.mockito.Mockito.spy;
import static org.mockito.Mockito.times;
import static org.mockito.Mockito.verify;
import static org.mockito.Mockito.when;

import android.content.Context;
import android.view.textservice.SentenceSuggestionsInfo;
import android.view.textservice.SpellCheckerSession;
import android.view.textservice.SuggestionsInfo;
import android.view.textservice.TextInfo;
import android.view.textservice.TextServicesManager;
import androidx.test.ext.junit.runners.AndroidJUnit4;
import io.flutter.embedding.engine.dart.DartExecutor;
import io.flutter.embedding.engine.systemchannels.SpellCheckChannel;
import io.flutter.plugin.common.BinaryMessenger;
import io.flutter.plugin.common.MethodCall;
import io.flutter.plugin.common.MethodChannel;
import io.flutter.plugin.common.StandardMethodCodec;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.Locale;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.mockito.ArgumentCaptor;

@RunWith(AndroidJUnit4.class)
public class SpellCheckPluginTest {

  private static void sendToBinaryMessageHandler(
      BinaryMessenger.BinaryMessageHandler binaryMessageHandler, String method, Object args) {
    MethodCall methodCall = new MethodCall(method, args);
    ByteBuffer encodedMethodCall = StandardMethodCodec.INSTANCE.encodeMethodCall(methodCall);
    binaryMessageHandler.onMessage(
        (ByteBuffer) encodedMethodCall.flip(), mock(BinaryMessenger.BinaryReply.class));
  }

  @SuppressWarnings("deprecation")
  // setMessageHandler is deprecated.
  @Test
  public void respondsToSpellCheckChannelMessage() {
    ArgumentCaptor<BinaryMessenger.BinaryMessageHandler> binaryMessageHandlerCaptor =
        ArgumentCaptor.forClass(BinaryMessenger.BinaryMessageHandler.class);
    DartExecutor mockBinaryMessenger = mock(DartExecutor.class);
    SpellCheckChannel.SpellCheckMethodHandler mockHandler =
        mock(SpellCheckChannel.SpellCheckMethodHandler.class);
    SpellCheckChannel spellCheckChannel = new SpellCheckChannel(mockBinaryMessenger);

    spellCheckChannel.setSpellCheckMethodHandler(mockHandler);

    verify(mockBinaryMessenger, times(1))
        .setMessageHandler(any(String.class), binaryMessageHandlerCaptor.capture());

    BinaryMessenger.BinaryMessageHandler binaryMessageHandler =
        binaryMessageHandlerCaptor.getValue();

    sendToBinaryMessageHandler(
        binaryMessageHandler,
        "SpellCheck.initiateSpellCheck",
        Arrays.asList("en-US", "Hello, wrold!"));

    verify(mockHandler)
        .initiateSpellCheck(eq("en-US"), eq("Hello, wrold!"), any(MethodChannel.Result.class));
  }

  @Test
  public void initiateSpellCheckPerformsSpellCheckWhenNoResultPending() {
    SpellCheckChannel fakeSpellCheckChannel = mock(SpellCheckChannel.class);
    TextServicesManager fakeTextServicesManager = mock(TextServicesManager.class);
    SpellCheckPlugin spellCheckPlugin =
        spy(new SpellCheckPlugin(fakeTextServicesManager, fakeSpellCheckChannel));
    MethodChannel.Result mockResult = mock(MethodChannel.Result.class);
    SpellCheckerSession fakeSpellCheckerSession = mock(SpellCheckerSession.class);

    when(fakeTextServicesManager.newSpellCheckerSession(
            null,
            new Locale.Builder().setLanguage("en").setRegion("US").build(),
            spellCheckPlugin,
            true))
        .thenReturn(fakeSpellCheckerSession);

    spellCheckPlugin.initiateSpellCheck("en-US", "Hello, wrold!", mockResult);

    verify(spellCheckPlugin).performSpellCheck("en-US", "Hello, wrold!");
  }

  @Test
  public void initiateSpellCheckReturnsNullWhenResultPending() {
    SpellCheckChannel fakeSpellCheckChannel = mock(SpellCheckChannel.class);
    TextServicesManager fakeTextServicesManager = mock(TextServicesManager.class);
    SpellCheckPlugin spellCheckPlugin =
        spy(new SpellCheckPlugin(fakeTextServicesManager, fakeSpellCheckChannel));
    MethodChannel.Result mockPendingResult = mock(MethodChannel.Result.class);
    MethodChannel.Result mockResult = mock(MethodChannel.Result.class);
    spellCheckPlugin.pendingResult = mockPendingResult;

    spellCheckPlugin.initiateSpellCheck("en-US", "Hello, wrold!", mockResult);

    verify(mockResult).success(isNull());
    verify(spellCheckPlugin, never()).performSpellCheck("en-US", "Hello, wrold!");
  }

  @Test
  public void initiateSpellCheckReturnsNullAndClearsPendingResultWhenSessionIsNull() {
    SpellCheckChannel fakeSpellCheckChannel = mock(SpellCheckChannel.class);
    TextServicesManager fakeTextServicesManager = mock(TextServicesManager.class);
    SpellCheckPlugin spellCheckPlugin =
        new SpellCheckPlugin(fakeTextServicesManager, fakeSpellCheckChannel);
    MethodChannel.Result firstResult = mock(MethodChannel.Result.class);
    MethodChannel.Result secondResult = mock(MethodChannel.Result.class);
    SpellCheckerSession fakeSession = mock(SpellCheckerSession.class);
    Locale english = new Locale.Builder().setLanguage("en").build();
    Locale spanishUS = new Locale.Builder().setLanguage("es").setRegion("US").build();

    when(fakeTextServicesManager.newSpellCheckerSession(null, english, spellCheckPlugin, true))
        .thenReturn(null);
    when(fakeTextServicesManager.newSpellCheckerSession(null, spanishUS, spellCheckPlugin, true))
        .thenReturn(fakeSession);

    // First request has no matching session: answers null and does not wedge pendingResult.
    spellCheckPlugin.initiateSpellCheck("en", "Thsi", firstResult);
    verify(firstResult).success(isNull());
    assertNull(spellCheckPlugin.pendingResult);

    // Subsequent request for a supported locale succeeds normally.
    spellCheckPlugin.initiateSpellCheck("es-US", "palabar", secondResult);
    verify(fakeSession).getSentenceSuggestions(any(TextInfo[].class), eq(5));
    assertEquals(secondResult, spellCheckPlugin.pendingResult);
  }

  @Test
  public void initiateSpellCheckClearsPendingResultWhenPerformSpellCheckThrows() {
    SpellCheckChannel fakeSpellCheckChannel = mock(SpellCheckChannel.class);
    TextServicesManager fakeTextServicesManager = mock(TextServicesManager.class);
    SpellCheckPlugin spellCheckPlugin =
        new SpellCheckPlugin(fakeTextServicesManager, fakeSpellCheckChannel);
    MethodChannel.Result mockResult = mock(MethodChannel.Result.class);
    Locale englishUS = new Locale.Builder().setLanguage("en").setRegion("US").build();

    when(fakeTextServicesManager.newSpellCheckerSession(null, englishUS, spellCheckPlugin, true))
        .thenThrow(new SecurityException("boom"));

    assertThrows(
        SecurityException.class,
        () -> spellCheckPlugin.initiateSpellCheck("en-US", "Hello", mockResult));
    assertNull(spellCheckPlugin.pendingResult);
  }

  @Test
  public void performSpellCheckRecreatesSessionWhenLocaleChangesOrDisconnected() {
    SpellCheckChannel fakeSpellCheckChannel = mock(SpellCheckChannel.class);
    TextServicesManager fakeTextServicesManager = mock(TextServicesManager.class);
    SpellCheckPlugin spellCheckPlugin =
        new SpellCheckPlugin(fakeTextServicesManager, fakeSpellCheckChannel);
    SpellCheckerSession enSession = mock(SpellCheckerSession.class);
    SpellCheckerSession esSession = mock(SpellCheckerSession.class);
    SpellCheckerSession reconnectedEsSession = mock(SpellCheckerSession.class);
    Locale enUS = new Locale.Builder().setLanguage("en").setRegion("US").build();
    Locale esUS = new Locale.Builder().setLanguage("es").setRegion("US").build();

    when(fakeTextServicesManager.newSpellCheckerSession(null, enUS, spellCheckPlugin, true))
        .thenReturn(enSession);
    when(fakeTextServicesManager.newSpellCheckerSession(null, esUS, spellCheckPlugin, true))
        .thenReturn(esSession, reconnectedEsSession);

    spellCheckPlugin.performSpellCheck("en-US", "wrold");
    spellCheckPlugin.performSpellCheck("es-US", "palabar");
    verify(enSession).close();
    verify(esSession).getSentenceSuggestions(any(TextInfo[].class), eq(5));

    when(esSession.isSessionDisconnected()).thenReturn(true);
    spellCheckPlugin.performSpellCheck("es-US", "palabar");
    verify(esSession).close();
    verify(reconnectedEsSession).getSentenceSuggestions(any(TextInfo[].class), eq(5));
  }

  @Test
  public void initiateSpellCheckRecoversAfterPendingRequestTimeout() {
    SpellCheckChannel fakeSpellCheckChannel = mock(SpellCheckChannel.class);
    TextServicesManager fakeTextServicesManager = mock(TextServicesManager.class);
    SpellCheckPlugin spellCheckPlugin =
        spy(new SpellCheckPlugin(fakeTextServicesManager, fakeSpellCheckChannel));
    SpellCheckerSession firstSession = mock(SpellCheckerSession.class);
    SpellCheckerSession secondSession = mock(SpellCheckerSession.class);
    MethodChannel.Result firstResult = mock(MethodChannel.Result.class);
    MethodChannel.Result rejectedResult = mock(MethodChannel.Result.class);
    MethodChannel.Result recoveredResult = mock(MethodChannel.Result.class);
    Locale enUS = new Locale.Builder().setLanguage("en").setRegion("US").build();

    when(fakeTextServicesManager.newSpellCheckerSession(null, enUS, spellCheckPlugin, true))
        .thenReturn(firstSession, secondSession);
    when(spellCheckPlugin.currentTimeMs())
        .thenReturn(1_000L, 1_500L, 1_000L + SpellCheckPlugin.PENDING_REQUEST_TIMEOUT_MS);

    spellCheckPlugin.initiateSpellCheck("en-US", "one", firstResult);

    // Within timeout: new request is canceled cleanly with null.
    spellCheckPlugin.initiateSpellCheck("en-US", "two", rejectedResult);
    verify(rejectedResult).success(isNull());
    assertEquals(firstResult, spellCheckPlugin.pendingResult);

    // Past timeout: stale request is released, stuck session is closed, new request runs.
    spellCheckPlugin.initiateSpellCheck("en-US", "three", recoveredResult);
    verify(firstResult).success(isNull());
    verify(firstSession).close();
    verify(secondSession).getSentenceSuggestions(any(TextInfo[].class), eq(5));
    assertEquals(recoveredResult, spellCheckPlugin.pendingResult);
  }

  @Test
  public void initiateSpellCheckRecoversWhenSessionDisconnectedWhilePending() {
    SpellCheckChannel fakeSpellCheckChannel = mock(SpellCheckChannel.class);
    TextServicesManager fakeTextServicesManager = mock(TextServicesManager.class);
    SpellCheckPlugin spellCheckPlugin =
        spy(new SpellCheckPlugin(fakeTextServicesManager, fakeSpellCheckChannel));
    SpellCheckerSession firstSession = mock(SpellCheckerSession.class);
    SpellCheckerSession secondSession = mock(SpellCheckerSession.class);
    MethodChannel.Result firstResult = mock(MethodChannel.Result.class);
    MethodChannel.Result recoveredResult = mock(MethodChannel.Result.class);
    Locale enUS = new Locale.Builder().setLanguage("en").setRegion("US").build();

    when(fakeTextServicesManager.newSpellCheckerSession(null, enUS, spellCheckPlugin, true))
        .thenReturn(firstSession, secondSession);
    when(spellCheckPlugin.currentTimeMs()).thenReturn(1_000L, 1_100L);

    spellCheckPlugin.initiateSpellCheck("en-US", "one", firstResult);
    when(firstSession.isSessionDisconnected()).thenReturn(true);

    spellCheckPlugin.initiateSpellCheck("en-US", "two", recoveredResult);
    verify(firstResult).success(isNull());
    verify(firstSession).close();
    verify(secondSession).getSentenceSuggestions(any(TextInfo[].class), eq(5));
    assertEquals(recoveredResult, spellCheckPlugin.pendingResult);
  }

  @Test
  public void onGetSentenceSuggestionsIgnoresCallbackWhenNoPendingResult() {
    SpellCheckPlugin spellCheckPlugin =
        new SpellCheckPlugin(mock(TextServicesManager.class), mock(SpellCheckChannel.class));

    // Must not throw NPE if a late callback arrives after destroy() or timeout.
    spellCheckPlugin.onGetSentenceSuggestions(new SentenceSuggestionsInfo[] {});
  }

  @Test
  public void destroyCompletesPendingResultWithNull() {
    SpellCheckPlugin spellCheckPlugin =
        new SpellCheckPlugin(mock(TextServicesManager.class), mock(SpellCheckChannel.class));
    MethodChannel.Result mockResult = mock(MethodChannel.Result.class);
    spellCheckPlugin.pendingResult = mockResult;

    spellCheckPlugin.destroy();

    verify(mockResult).success(isNull());
    assertNull(spellCheckPlugin.pendingResult);
  }

  @Test
  public void destroyClosesSpellCheckerSessionAndClearsSpellCheckMethodHandler() {
    Context fakeContext = mock(Context.class);
    SpellCheckChannel fakeSpellCheckChannel = mock(SpellCheckChannel.class);
    TextServicesManager fakeTextServicesManager = mock(TextServicesManager.class);
    when(fakeContext.getSystemService(Context.TEXT_SERVICES_MANAGER_SERVICE))
        .thenReturn(fakeTextServicesManager);
    SpellCheckPlugin spellCheckPlugin =
        spy(new SpellCheckPlugin(fakeTextServicesManager, fakeSpellCheckChannel));
    SpellCheckerSession fakeSpellCheckerSession = mock(SpellCheckerSession.class);

    when(fakeTextServicesManager.newSpellCheckerSession(
            null,
            new Locale.Builder().setLanguage("en").setRegion("US").build(),
            spellCheckPlugin,
            true))
        .thenReturn(fakeSpellCheckerSession);

    spellCheckPlugin.performSpellCheck("en-US", "Hello, wrold!");
    spellCheckPlugin.destroy();

    verify(fakeSpellCheckChannel).setSpellCheckMethodHandler(isNull());
    verify(fakeSpellCheckerSession).close();
  }

  @Test
  public void performSpellCheckSendsRequestToAndroidSpellCheckService() {
    Context fakeContext = mock(Context.class);
    SpellCheckChannel fakeSpellCheckChannel = mock(SpellCheckChannel.class);
    TextServicesManager fakeTextServicesManager = mock(TextServicesManager.class);
    when(fakeContext.getSystemService(Context.TEXT_SERVICES_MANAGER_SERVICE))
        .thenReturn(fakeTextServicesManager);
    SpellCheckPlugin spellCheckPlugin =
        spy(new SpellCheckPlugin(fakeTextServicesManager, fakeSpellCheckChannel));
    SpellCheckerSession fakeSpellCheckerSession = mock(SpellCheckerSession.class);
    Locale english_US = new Locale.Builder().setLanguage("en").setRegion("US").build();

    when(fakeTextServicesManager.newSpellCheckerSession(null, english_US, spellCheckPlugin, true))
        .thenReturn(fakeSpellCheckerSession);

    int maxSuggestions = 5;
    ArgumentCaptor<TextInfo[]> textInfosCaptor = ArgumentCaptor.forClass(TextInfo[].class);
    ArgumentCaptor<Integer> maxSuggestionsCaptor = ArgumentCaptor.forClass(Integer.class);

    spellCheckPlugin.performSpellCheck("en-US", "Hello, wrold!");

    verify(fakeSpellCheckerSession)
        .getSentenceSuggestions(textInfosCaptor.capture(), maxSuggestionsCaptor.capture());
    assertEquals("Hello, wrold!", textInfosCaptor.getValue()[0].getText());
    assertEquals(Integer.valueOf(maxSuggestions), maxSuggestionsCaptor.getValue());
  }

  @Test
  public void performSpellCheckCreatesNewSpellCheckerSession() {
    Context fakeContext = mock(Context.class);
    SpellCheckChannel fakeSpellCheckChannel = mock(SpellCheckChannel.class);
    TextServicesManager fakeTextServicesManager = mock(TextServicesManager.class);
    when(fakeContext.getSystemService(Context.TEXT_SERVICES_MANAGER_SERVICE))
        .thenReturn(fakeTextServicesManager);
    SpellCheckPlugin spellCheckPlugin =
        spy(new SpellCheckPlugin(fakeTextServicesManager, fakeSpellCheckChannel));
    SpellCheckerSession fakeSpellCheckerSession = mock(SpellCheckerSession.class);
    Locale english_US = new Locale.Builder().setLanguage("en").setRegion("US").build();

    when(fakeTextServicesManager.newSpellCheckerSession(null, english_US, spellCheckPlugin, true))
        .thenReturn(fakeSpellCheckerSession);

    spellCheckPlugin.performSpellCheck("en-US", "Hello, worl!");
    spellCheckPlugin.performSpellCheck("en-US", "Hello, world!");

    verify(fakeTextServicesManager, times(1))
        .newSpellCheckerSession(null, english_US, spellCheckPlugin, true);
  }

  @Test
  public void onGetSentenceSuggestionsResultsWithSuccessAndNoResultsProperly() {
    TextServicesManager fakeTextServicesManager = mock(TextServicesManager.class);
    SpellCheckChannel fakeSpellCheckChannel = mock(SpellCheckChannel.class);
    SpellCheckPlugin spellCheckPlugin =
        spy(new SpellCheckPlugin(fakeTextServicesManager, fakeSpellCheckChannel));
    MethodChannel.Result mockResult = mock(MethodChannel.Result.class);
    spellCheckPlugin.pendingResult = mockResult;

    spellCheckPlugin.onGetSentenceSuggestions(new SentenceSuggestionsInfo[] {});

    verify(mockResult).success(new ArrayList<HashMap<String, Object>>());
  }

  @Test
  public void onGetSentenceSuggestionsResultsWithSuccessAndResultsProperly() {
    TextServicesManager fakeTextServicesManager = mock(TextServicesManager.class);
    SpellCheckChannel fakeSpellCheckChannel = mock(SpellCheckChannel.class);
    SpellCheckPlugin spellCheckPlugin =
        spy(new SpellCheckPlugin(fakeTextServicesManager, fakeSpellCheckChannel));
    MethodChannel.Result mockResult = mock(MethodChannel.Result.class);
    spellCheckPlugin.pendingResult = mockResult;

    spellCheckPlugin.onGetSentenceSuggestions(
        new SentenceSuggestionsInfo[] {
          new SentenceSuggestionsInfo(
              (new SuggestionsInfo[] {
                new SuggestionsInfo(
                    SuggestionsInfo.RESULT_ATTR_LOOKS_LIKE_TYPO,
                    new String[] {"world", "word", "old"})
              }),
              new int[] {7},
              new int[] {5})
        });

    ArrayList<HashMap<String, Object>> expectedResults = new ArrayList<HashMap<String, Object>>();
    HashMap<String, Object> expectedResult = new HashMap<String, Object>();

    expectedResult.put(SpellCheckPlugin.START_INDEX_KEY, 7);
    expectedResult.put(SpellCheckPlugin.END_INDEX_KEY, 12);
    expectedResult.put(
        SpellCheckPlugin.SUGGESTIONS_KEY,
        new ArrayList<String>(Arrays.asList("world", "word", "old")));
    expectedResults.add(expectedResult);

    verify(mockResult).success(expectedResults);
  }

  @Test
  public void onGetSentenceSuggestionsResultsWithSuccessAndNoResultsWhenSuggestionsAreInvalid() {
    TextServicesManager fakeTextServicesManager = mock(TextServicesManager.class);
    SpellCheckChannel fakeSpellCheckChannel = mock(SpellCheckChannel.class);
    SpellCheckPlugin spellCheckPlugin =
        spy(new SpellCheckPlugin(fakeTextServicesManager, fakeSpellCheckChannel));
    MethodChannel.Result mockResult = mock(MethodChannel.Result.class);
    spellCheckPlugin.pendingResult = mockResult;

    spellCheckPlugin.onGetSentenceSuggestions(
        new SentenceSuggestionsInfo[] {
          new SentenceSuggestionsInfo(
              (new SuggestionsInfo[] {
                new SuggestionsInfo(
                    SuggestionsInfo.RESULT_ATTR_LOOKS_LIKE_TYPO,
                    // This is the suggestion that may be provided by the Samsung spell checker:
                    new String[] {""})
              }),
              new int[] {7},
              new int[] {5})
        });

    verify(mockResult).success(new ArrayList<HashMap<String, Object>>());
  }

  @Test
  public void onGetSentenceSuggestionsResultsWithSuccessAndNoResultsWhenSuggestionsAreInvalid2() {
    TextServicesManager fakeTextServicesManager = mock(TextServicesManager.class);
    SpellCheckChannel fakeSpellCheckChannel = mock(SpellCheckChannel.class);
    SpellCheckPlugin spellCheckPlugin =
        spy(new SpellCheckPlugin(fakeTextServicesManager, fakeSpellCheckChannel));
    MethodChannel.Result mockResult = mock(MethodChannel.Result.class);
    spellCheckPlugin.pendingResult = mockResult;

    spellCheckPlugin.onGetSentenceSuggestions(
        new SentenceSuggestionsInfo[] {
          // This "suggestion" may be provided by the Samsung spell checker:
          null
        });

    verify(mockResult).success(new ArrayList<HashMap<String, Object>>());
  }
}
