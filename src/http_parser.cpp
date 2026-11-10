#include "http_parser.hpp"
#include <algorithm>
#include <cctype>
#include <charconv>
#include <sstream>

namespace http {

ParseResult HttpParser::parse(const std::string& buffer) {
    const std::size_t headerEnd = buffer.find("\r\n\r\n");
    constexpr std::size_t maxHeaderBytes = 64 * 1024;
    constexpr std::size_t maxBodyBytes = 8 * 1024 * 1024;
    if ((headerEnd == std::string::npos && buffer.size() > maxHeaderBytes) ||
        (headerEnd != std::string::npos && headerEnd > maxHeaderBytes))
        return {ParseStatus::BadRequest, std::nullopt, 0};
    if (headerEnd == std::string::npos) return {ParseStatus::Incomplete, std::nullopt, 0};
    const std::string headerBlock = buffer.substr(0, headerEnd);
    std::istringstream stream(headerBlock);
    HttpRequest request;
    std::string requestLine;
    if (!std::getline(stream, requestLine)) return {ParseStatus::BadRequest, std::nullopt, 0};
    if (!requestLine.empty() && requestLine.back() == '\r') requestLine.pop_back();
    std::istringstream requestLineStream(requestLine);
    if (!(requestLineStream >> request.method >> request.path >> request.version)) return {ParseStatus::BadRequest, std::nullopt, 0};
    std::string extra;
    if ((request.version != "HTTP/1.1" && request.version != "HTTP/1.0") || requestLineStream >> extra)
        return {ParseStatus::BadRequest, std::nullopt, 0};
    std::string line;
    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::size_t colon = line.find(':');
        if (colon == std::string::npos) return {ParseStatus::BadRequest, std::nullopt, 0};
        const auto key = toLower(line.substr(0, colon));
        if (key.empty() || std::any_of(key.begin(), key.end(), [](unsigned char c) { return std::isspace(c); }))
            return {ParseStatus::BadRequest, std::nullopt, 0};
        // Only Content-Length framing is implemented. Reject ambiguous framing
        // rather than interpreting the same bytes as a second request.
        if (key == "transfer-encoding" || (key == "content-length" && request.headers.contains(key)))
            return {ParseStatus::BadRequest, std::nullopt, 0};
        request.headers[key] = trim(line.substr(colon + 1));
    }
    std::size_t contentLength = 0;
    auto it = request.headers.find("content-length");
    if (it != request.headers.end()) {
        const auto& value = it->second;
        const auto parsed = std::from_chars(value.data(), value.data() + value.size(), contentLength);
        if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || contentLength > maxBodyBytes)
            return {ParseStatus::BadRequest, std::nullopt, 0};
    }
    const std::size_t totalNeeded = headerEnd + 4 + contentLength;
    if (buffer.size() < totalNeeded) return {ParseStatus::Incomplete, std::nullopt, 0};
    request.body = buffer.substr(headerEnd + 4, contentLength);
    return {ParseStatus::Complete, request, totalNeeded};
}

std::string HttpParser::toLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c){ return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string HttpParser::trim(const std::string& s) {
    std::size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
    std::size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
    return s.substr(start, end - start);
}

}
