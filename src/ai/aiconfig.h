#pragma once

#include <QList>
#include <QString>
#include <QUrl>

namespace Ai {

enum class ApiFormat {
    OpenAi,     // OpenAI 兼容接口（/chat/completions）：OpenAI、DeepSeek、通义千问、智谱、硅基流动、Ollama 等
    Anthropic,  // Anthropic 原生接口（/v1/messages）：Claude
};

struct ProviderPreset
{
    QString id;
    QString name;
    ApiFormat format = ApiFormat::OpenAi;
    QString baseUrl;
    QString defaultModel;
    bool keyOptional = false;  // 本地 Ollama 等可不填 API Key
};

// AI 助手接入配置（仅存本机 QSettings，不随方案 / 配置导出，避免泄露 API Key）
struct Config
{
    QString providerId = QStringLiteral("deepseek");
    ApiFormat format = ApiFormat::OpenAi;
    QString baseUrl = QStringLiteral("https://api.deepseek.com/v1");
    QString apiKey;
    QString model = QStringLiteral("deepseek-chat");
    QString extraSystemPrompt;
    int maxTokens = 4096;
    double temperature = 0.2;

    static QList<ProviderPreset> presets();
    static ProviderPreset presetById(const QString &id);

    static Config load();
    void save() const;

    bool isReady(QString *reason = nullptr) const;
    QUrl endpointUrl() const;
};

} // namespace Ai
